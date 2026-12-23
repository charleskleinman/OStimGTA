// src/audio_engine.h — Zero-external-lib XAudio2 3D-panned WAV sound engine for OStimGTA.
// Dynamically loads xaudio2_9.dll (fallback xaudio2_8.dll) via LoadLibraryW + GetProcAddress
// into a process-persistent PersistentXAudioCtx (published via __OSTIMGTA_XAUDIO_CTX_V1) with
// process-heap active PCM buffers. NEVER touches XAudio2/COM or calls FreeLibrary under
// DllMain Loader Lock, eliminating 100% of ViceHook Insert reload deadlocks and audio UAFs.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <xaudio2.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "natives.h"

namespace ostim {

#ifndef OSTIM_PENGVIN

class AudioEngine {
public:
    static constexpr int         kMaxVoices         = 16;
    static constexpr float       kPi                = 3.14159265358979323846f;
    static constexpr uint32_t    kPersistentMagic   = 0x4F534155u;  // "OSAU"
    static constexpr uint32_t    kPersistentVersion = 1u;
    static constexpr const char* kPersistentEnvVar  = "__OSTIMGTA_XAUDIO_CTX_V1";

    struct PersistentVoiceSlot {
        IXAudio2SourceVoice* voice;
        uint16_t             channels;
        uint32_t             sampleRate;
        uint16_t             bitsPerSample;
        ULONGLONG            startedTick;
        uint8_t*             activePcm;
        size_t               activePcmCap;
    };

    struct PersistentXAudioCtx {
        uint32_t                magic;
        uint32_t                version;
        HMODULE                 xaudioMod;
        IXAudio2*               xaudio;
        IXAudio2MasteringVoice* masterVoice;
        uint32_t                masterChannels;
        uint32_t                voiceCount;
        PersistentVoiceSlot     voices[kMaxVoices];
    };
    static_assert(std::is_trivially_copyable_v<PersistentXAudioCtx>,
                  "PersistentXAudioCtx must be trivially copyable for SEH peek");

    AudioEngine() = default;
    // Safe no-op with respect to XAudio2/COM: NEVER calls any XAudio2 method, FreeLibrary,
    // or HeapFree on PersistentXAudioCtx / activePcm (may run under DllMain Loader Lock).
    ~AudioEngine() = default;

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // Initializes or reattaches to process-persistent XAudio2 (MUST run on script thread,
    // NEVER under Loader Lock) and caches all .wav clips under `<baseDir>\sounds\`.
    bool init(const std::wstring& baseDir) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (ready_ && ctx_) return true;

        // Best-effort COM init via dynamic ole32.dll lookup (no ole32.lib static link needed)
        initComDynamic();

        PersistentXAudioCtx* ctx = findPersistentCtx();
        if (ctx) {
            // Reattach to existing process-persistent XAudio2 instance; stop any voices
            // safely OUTSIDE Loader Lock before loading new clips.
            stopAllCtxVoices(ctx);
        } else {
            // First load in this process: load XAudio2 (2.9 on Win10/11, fallback 2.8)
            HMODULE xaudioMod = LoadLibraryW(L"xaudio2_9.dll");
            if (!xaudioMod) xaudioMod = LoadLibraryW(L"xaudio2_8.dll");
            if (!xaudioMod) return false;

            using XAudio2CreateFn = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
            auto createFn = reinterpret_cast<XAudio2CreateFn>(
                GetProcAddress(xaudioMod, "XAudio2Create"));
            if (!createFn) {
                FreeLibrary(xaudioMod);
                return false;
            }

            IXAudio2* xa = nullptr;
            if (FAILED(createFn(&xa, 0, XAUDIO2_DEFAULT_PROCESSOR)) || !xa) {
                FreeLibrary(xaudioMod);
                return false;
            }

            IXAudio2MasteringVoice* mv = nullptr;
            if (FAILED(xa->CreateMasteringVoice(&mv)) || !mv) {
                guardedReleaseXAudio(xa);
                FreeLibrary(xaudioMod);
                return false;
            }

            // Pin xaudio2 DLL for process lifetime so it NEVER unloads under Loader Lock
            HMODULE pinnedMod = nullptr;
            GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(createFn),
                &pinnedMod);

            ctx = static_cast<PersistentXAudioCtx*>(
                HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(PersistentXAudioCtx)));
            if (!ctx) {
                guardedDestroyMasteringVoice(mv);
                guardedReleaseXAudio(xa);
                return false;
            }

            XAUDIO2_VOICE_DETAILS masterDetails{};
            mv->GetVoiceDetails(&masterDetails);
            const uint32_t dstCh = std::max<uint32_t>(1u, std::min<uint32_t>(masterDetails.InputChannels, 8u));

            ctx->magic          = kPersistentMagic;
            ctx->version        = kPersistentVersion;
            ctx->xaudioMod      = pinnedMod ? pinnedMod : xaudioMod;
            ctx->xaudio         = xa;
            ctx->masterVoice    = mv;
            ctx->masterChannels = dstCh;
            ctx->voiceCount     = kMaxVoices;

            char envBuf[48] = {};
            std::snprintf(envBuf, sizeof(envBuf), "%llX",
                          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(ctx)));
            SetEnvironmentVariableA(kPersistentEnvVar, envBuf);
        }

        ctx_            = ctx;
        masterChannels_ = std::max<uint32_t>(1u, std::min<uint32_t>(ctx_->masterChannels, 8u));
        ctx_->masterVoice->SetVolume(muted_ ? 0.0f : volume_);

        // Resolve sounds root (supports passing either `...\OStimGTA` or `...\OStimGTA\sounds`)
        categories_.clear();
        lastPlayedIdx_.clear();
        totalClips_ = 0;

        std::wstring soundsRoot = trimTrailingSlash(baseDir);
        if (!endsWithInsensitive(soundsRoot, L"\\sounds")) {
            soundsRoot += L"\\sounds";
        }

        loadCategoryLocked("moan_f",    soundsRoot + L"\\actor\\moan\\female");
        loadCategoryLocked("moan_m",    soundsRoot + L"\\actor\\moan\\male");
        loadCategoryLocked("climax_f",  soundsRoot + L"\\actor\\climax\\female");
        loadCategoryLocked("climax_m",  soundsRoot + L"\\actor\\climax\\male");
        loadCategoryLocked("thrust",    soundsRoot + L"\\effects\\thrust");
        loadCategoryLocked("suck",      soundsRoot + L"\\effects\\suck");
        loadCategoryLocked("suck_stop", soundsRoot + L"\\effects\\suck_stop");
        loadCategoryLocked("spank",     soundsRoot + L"\\effects\\spank");
        loadCategoryLocked("hj",        soundsRoot + L"\\effects\\HJ");

        rngState_ = static_cast<uint32_t>(GetTickCount64() & 0xFFFFFFFFULL) | 1u;
        ready_    = true;
        return true;
    }

    // UTF-8 overload for callers holding std::string paths
    bool init(const std::string& baseDirUtf8) {
        return init(utf8ToWide(baseDirUtf8));
    }

    // Loader-lock-safe detach: NEVER calls any XAudio2 method, NEVER calls FreeLibrary,
    // and NEVER frees PersistentXAudioCtx or activePcm (which live for the process lifetime).
    void shutdown(bool /*processTerminating*/ = false) {
        std::lock_guard<std::mutex> lock(mtx_);
        ready_ = false;
        ctx_   = nullptr;
        categories_.clear();
        lastPlayedIdx_.clear();
        totalClips_ = 0;
    }

    void setVolume(float vol) {
        std::lock_guard<std::mutex> lock(mtx_);
        volume_ = std::clamp(vol, 0.0f, 1.0f);
        if (ctx_ && ctx_->masterVoice) {
            ctx_->masterVoice->SetVolume(muted_ ? 0.0f : volume_);
        }
    }

    float getVolume() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return volume_;
    }

    void setMoanVolume(float vol) {
        std::lock_guard<std::mutex> lock(mtx_);
        moanVolume_ = std::clamp(vol, 0.0f, 1.0f);
    }

    float getMoanVolume() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return moanVolume_;
    }

    void setSfxVolume(float vol) {
        std::lock_guard<std::mutex> lock(mtx_);
        sfxVolume_ = std::clamp(vol, 0.0f, 1.0f);
    }

    float getSfxVolume() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return sfxVolume_;
    }

    void setMuted(bool muted) {
        std::lock_guard<std::mutex> lock(mtx_);
        muted_ = muted;
        if (ctx_ && ctx_->masterVoice) {
            ctx_->masterVoice->SetVolume(muted_ ? 0.0f : volume_);
        }
    }

    bool isMuted() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return muted_;
    }

    bool isReady() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return ready_ && ctx_ != nullptr;
    }

    size_t totalClipsLoaded() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return totalClips_;
    }

    // Script-thread playback stop (NEVER call from DllMain!).
    void stopAll() {
        std::lock_guard<std::mutex> lock(mtx_);
        if (ctx_) {
            stopAllCtxVoices(ctx_);
        }
    }

    void stop() { stopAll(); }

    // Plays a random cached WAV clip from `cat` with 3D stereo panning & distance attenuation.
    // Copies PCM bytes into the voice slot's process-persistent HeapAlloc buffer BEFORE
    // submitting so unloading OStimGTA.asi mid-playback cannot cause a use-after-free.
    bool playCategory(const std::string& cat,
                      Vector3 soundPos,
                      Vector3 camPos,
                      float camYawRad,
                      float pitchScale = 1.0f) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!ready_ || !ctx_ || !ctx_->xaudio || !ctx_->masterVoice || muted_ || volume_ <= 0.001f) {
            return false;
        }

        const bool  isVocal = (cat.rfind("moan", 0) == 0 || cat.rfind("climax", 0) == 0);
        const float catVol  = isVocal ? moanVolume_ : sfxVolume_;
        if (catVol <= 0.001f) return false;

        auto it = categories_.find(cat);
        if (it == categories_.end() || it->second.empty()) return false;
        const auto& clips = it->second;

        // Pick random clip avoiding immediate back-to-back repeat when > 1 clip exists
        size_t idx = nextRand() % clips.size();
        auto lastIt = lastPlayedIdx_.find(cat);
        if (clips.size() > 1 && lastIt != lastPlayedIdx_.end() && lastIt->second == idx) {
            idx = (idx + 1 + (nextRand() % (clips.size() - 1))) % clips.size();
        }
        lastPlayedIdx_[cat] = idx;
        const WavClip& clip = clips[idx];
        if (clip.pcm.empty()) return false;

        // Compute distance attenuation & stereo panning from (soundPos - camPos) and camRight
        const float dx   = soundPos.x - camPos.x;
        const float dy   = soundPos.y - camPos.y;
        const float dz   = soundPos.z - camPos.z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

        constexpr float kRefDist = 1.25f;
        constexpr float kMaxDist = 28.0f;
        if (dist >= kMaxDist) return false;

        float atten = 1.0f;
        if (dist > kRefDist) {
            atten = 1.0f / (1.0f + 0.24f * (dist - kRefDist));
            const float edgeFade = std::clamp((kMaxDist - dist) / 4.0f, 0.0f, 1.0f);
            atten *= edgeFade;
        }
        atten = std::clamp(atten, 0.0f, 1.0f);
        if (atten <= 0.005f) return false;

        // GTA VI camera right vector from yaw: right = (cos(yaw), sin(yaw), 0)
        float pan = 0.0f;
        if (dist > 0.05f) {
            const float rx = std::cos(camYawRad);
            const float ry = std::sin(camYawRad);
            pan = std::clamp((dx * rx + dy * ry) / dist, -1.0f, 1.0f);
        }

        // Constant-power stereo pan law
        const float panAngle  = (pan + 1.0f) * 0.25f * kPi;
        const float leftGain  = std::cos(panAngle) * atten;
        const float rightGain = std::sin(panAngle) * atten;

        // Acquire an idle voice (preferring matching channel/rate/bits) or steal oldest voice
        PersistentVoiceSlot* slot = acquireVoiceSlotLocked(clip.wfx);
        if (!slot || !slot->voice) return false;

        // Stop & flush BEFORE touching slot->activePcm so XAudio2 is not reading it
        guardedStopVoice(slot->voice);

        const size_t needBytes = clip.pcm.size();
        if (!ensureSlotPcmCapacity(*slot, needBytes)) {
            return false;
        }
        std::memcpy(slot->activePcm, clip.pcm.data(), needBytes);

        const float clampedPitch = std::clamp(std::isfinite(pitchScale) ? pitchScale : 1.0f, 0.5f, 2.0f);
        slot->voice->SetFrequencyRatio(clampedPitch);
        slot->voice->SetVolume(catVol);

        // Apply stereo output matrix (supports both mono and stereo WAV clips onto 1..8 channel output)
        const uint32_t srcCh = clip.wfx.nChannels;
        const uint32_t dstCh = masterChannels_;
        float matrix[16] = {};  // max 2 * 8 = 16 floats
        if (dstCh == 1) {
            if (srcCh == 1) {
                matrix[0] = atten;
            } else {
                matrix[0] = atten * 0.5f;
                matrix[1] = atten * 0.5f;
            }
        } else {
            // Element layout: matrix[dstChannel * srcChannels + srcChannel]
            if (srcCh == 1) {
                matrix[0] = leftGain;   // dst 0 (FL) <- src 0
                matrix[1] = rightGain;  // dst 1 (FR) <- src 0
            } else {
                constexpr float kInvSqrt2 = 0.70710678f;
                matrix[0] = leftGain  * kInvSqrt2;  // dst 0 <- src 0
                matrix[1] = leftGain  * kInvSqrt2;  // dst 0 <- src 1
                matrix[2] = rightGain * kInvSqrt2;  // dst 1 <- src 0
                matrix[3] = rightGain * kInvSqrt2;  // dst 1 <- src 1
            }
        }
        slot->voice->SetOutputMatrix(ctx_->masterVoice, srcCh, dstCh, matrix);

        XAUDIO2_BUFFER buf{};
        buf.AudioBytes = static_cast<UINT32>(needBytes);
        buf.pAudioData = slot->activePcm;
        buf.Flags      = XAUDIO2_END_OF_STREAM;

        if (FAILED(slot->voice->SubmitSourceBuffer(&buf))) {
            return false;
        }
        if (FAILED(slot->voice->Start(0))) {
            return false;
        }

        slot->startedTick = GetTickCount64();
        return true;
    }

private:
    struct WavClip {
        WAVEFORMATEX         wfx{};
        std::vector<uint8_t> pcm;
    };

    // Pure-C SEH helpers (ZERO C++ objects with destructors inside __try!)
    static bool guardedPeekCtx(uintptr_t addr, PersistentXAudioCtx* out) {
        if (addr < 0x10000 || !out) return false;
        __try {
            std::memcpy(out, reinterpret_cast<const void*>(addr), sizeof(PersistentXAudioCtx));
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static void guardedStopVoice(IXAudio2SourceVoice* v) {
        if (!v) return;
        __try {
            v->Stop(0);
            v->FlushSourceBuffers();
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void guardedDestroySourceVoice(IXAudio2SourceVoice* v) {
        if (!v) return;
        __try {
            v->Stop(0);
            v->FlushSourceBuffers();
            v->DestroyVoice();
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void guardedDestroyMasteringVoice(IXAudio2MasteringVoice* mv) {
        if (!mv) return;
        __try {
            mv->DestroyVoice();
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void guardedReleaseXAudio(IXAudio2* xa) {
        if (!xa) return;
        __try {
            xa->StopEngine();
            xa->Release();
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static PersistentXAudioCtx* findPersistentCtx() {
        char envBuf[48] = {};
        const DWORD n = GetEnvironmentVariableA(kPersistentEnvVar, envBuf, static_cast<DWORD>(sizeof(envBuf)));
        if (n == 0 || n >= sizeof(envBuf)) return nullptr;
        const uintptr_t addr = static_cast<uintptr_t>(_strtoui64(envBuf, nullptr, 16));
        if (addr < 0x10000) return nullptr;

        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) ||
            mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
            return nullptr;
        }
        if (addr + sizeof(PersistentXAudioCtx) >
            reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) {
            return nullptr;
        }

        PersistentXAudioCtx probe{};
        if (!guardedPeekCtx(addr, &probe)) return nullptr;
        if (probe.magic != kPersistentMagic || probe.version != kPersistentVersion ||
            !probe.xaudio || !probe.masterVoice) {
            return nullptr;
        }
        return reinterpret_cast<PersistentXAudioCtx*>(addr);
    }

    static void stopAllCtxVoices(PersistentXAudioCtx* ctx) {
        if (!ctx) return;
        for (int i = 0; i < kMaxVoices; ++i) {
            if (ctx->voices[i].voice) {
                guardedStopVoice(ctx->voices[i].voice);
                ctx->voices[i].startedTick = 0;
            }
        }
    }

    static bool ensureSlotPcmCapacity(PersistentVoiceSlot& slot, size_t needBytes) {
        if (needBytes == 0) return false;
        if (slot.activePcm && slot.activePcmCap >= needBytes) return true;
        const size_t newCap = std::max<size_t>(needBytes, std::max<size_t>(slot.activePcmCap * 2u, 65536u));
        HANDLE heap = GetProcessHeap();
        void* mem = slot.activePcm
                        ? HeapReAlloc(heap, 0, slot.activePcm, newCap)
                        : HeapAlloc(heap, 0, newCap);
        if (!mem) return false;
        slot.activePcm    = static_cast<uint8_t*>(mem);
        slot.activePcmCap = newCap;
        return true;
    }

    static void initComDynamic() {
        HMODULE ole = GetModuleHandleW(L"ole32.dll");
        if (!ole) ole = LoadLibraryW(L"ole32.dll");
        if (!ole) return;
        using CoInitExFn = HRESULT(WINAPI*)(LPVOID, DWORD);
        auto fn = reinterpret_cast<CoInitExFn>(GetProcAddress(ole, "CoInitializeEx"));
        if (fn) {
            // COINIT_MULTITHREADED = 0x0; ignore RPC_E_CHANGED_MODE if already initialized on thread
            (void)fn(nullptr, 0x0u);
        }
    }

    static std::wstring utf8ToWide(const std::string& s) {
        if (s.empty()) return {};
        const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (needed <= 0) return {};
        std::wstring out(static_cast<size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
        return out;
    }

    static std::wstring trimTrailingSlash(std::wstring p) {
        while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) {
            p.pop_back();
        }
        return p;
    }

    static bool endsWithInsensitive(const std::wstring& s, const std::wstring& suffix) {
        if (s.size() < suffix.size()) return false;
        const size_t off = s.size() - suffix.size();
        for (size_t i = 0; i < suffix.size(); ++i) {
            if (towlower(s[off + i]) != towlower(suffix[i])) return false;
        }
        return true;
    }

    static bool parseWavFile(const std::wstring& filePath, WavClip& outClip) {
        std::ifstream f(filePath, std::ios::binary | std::ios::ate);
        if (!f.is_open()) return false;
        const std::streamoff sz = f.tellg();
        if (sz < 44 || sz > 32 * 1024 * 1024) return false;

        std::vector<uint8_t> raw(static_cast<size_t>(sz));
        f.seekg(0, std::ios::beg);
        if (!f.read(reinterpret_cast<char*>(raw.data()), sz)) return false;

        if (std::memcmp(raw.data(), "RIFF", 4) != 0 || std::memcmp(raw.data() + 8, "WAVE", 4) != 0) {
            return false;
        }

        bool haveFmt  = false;
        bool haveData = false;
        WAVEFORMATEX wfx{};
        std::vector<uint8_t> pcm;

        size_t pos = 12;
        while (pos + 8 <= raw.size()) {
            const uint8_t* hdr = raw.data() + pos;
            uint32_t chunkSize = 0;
            std::memcpy(&chunkSize, hdr + 4, 4);
            pos += 8;
            if (pos + chunkSize > raw.size()) break;

            if (std::memcmp(hdr, "fmt ", 4) == 0 && chunkSize >= 16) {
                uint16_t formatTag     = 0;
                uint16_t channels      = 0;
                uint32_t sampleRate    = 0;
                uint32_t avgBytesPerS  = 0;
                uint16_t blockAlign    = 0;
                uint16_t bitsPerSample = 0;
                std::memcpy(&formatTag,     raw.data() + pos + 0,  2);
                std::memcpy(&channels,      raw.data() + pos + 2,  2);
                std::memcpy(&sampleRate,    raw.data() + pos + 4,  4);
                std::memcpy(&avgBytesPerS,  raw.data() + pos + 8,  4);
                std::memcpy(&blockAlign,    raw.data() + pos + 12, 2);
                std::memcpy(&bitsPerSample, raw.data() + pos + 14, 2);

                bool isPcm = (formatTag == WAVE_FORMAT_PCM);
                // Also accept WAVE_FORMAT_EXTENSIBLE when SubFormat GUID is KSDATAFORMAT_SUBTYPE_PCM
                if (formatTag == 0xFFFEu && chunkSize >= 40) {
                    static constexpr uint8_t kPcmGuid[16] = {
                        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                        0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
                    };
                    if (std::memcmp(raw.data() + pos + 24, kPcmGuid, 16) == 0) {
                        isPcm = true;
                    }
                }

                if (isPcm && (channels == 1 || channels == 2) &&
                    bitsPerSample == 16 && sampleRate >= 8000 && sampleRate <= 192000) {
                    wfx.wFormatTag      = WAVE_FORMAT_PCM;
                    wfx.nChannels       = channels;
                    wfx.nSamplesPerSec  = sampleRate;
                    wfx.wBitsPerSample  = bitsPerSample;
                    wfx.nBlockAlign     = (blockAlign != 0) ? blockAlign : static_cast<uint16_t>(channels * (bitsPerSample / 8));
                    wfx.nAvgBytesPerSec = (avgBytesPerS != 0) ? avgBytesPerS : (sampleRate * wfx.nBlockAlign);
                    wfx.cbSize          = 0;
                    haveFmt             = true;
                }
            } else if (std::memcmp(hdr, "data", 4) == 0 && chunkSize > 0) {
                pcm.assign(raw.data() + pos, raw.data() + pos + chunkSize);
                haveData = true;
            }

            // RIFF chunks are 2-byte word-aligned
            pos += (static_cast<size_t>(chunkSize) + 1u) & ~static_cast<size_t>(1u);
        }

        if (!haveFmt || !haveData || pcm.empty()) return false;
        outClip.wfx = wfx;
        outClip.pcm = std::move(pcm);
        return true;
    }

    void loadCategoryLocked(const std::string& catName, const std::wstring& dirPath) {
        WIN32_FIND_DATAW fd{};
        const std::wstring pattern = dirPath + L"\\*.wav";
        HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
        if (hFind == INVALID_HANDLE_VALUE) return;

        auto& vec = categories_[catName];
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            WavClip clip{};
            if (parseWavFile(dirPath + L"\\" + fd.cFileName, clip)) {
                vec.push_back(std::move(clip));
                ++totalClips_;
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    void destroyVoiceSlot(PersistentVoiceSlot& s) {
        if (s.voice) {
            guardedDestroySourceVoice(s.voice);
            s.voice = nullptr;
        }
        s.channels      = 0;
        s.sampleRate    = 0;
        s.bitsPerSample = 0;
        s.startedTick   = 0;
        // Keep s.activePcm / s.activePcmCap allocated in process heap for reuse
    }

    PersistentVoiceSlot* acquireVoiceSlotLocked(const WAVEFORMATEX& wfx) {
        if (!ctx_ || !ctx_->xaudio) return nullptr;

        int exactIdle  = -1;
        int emptySlot  = -1;
        int anyIdle    = -1;
        int oldestBusy = 0;
        ULONGLONG oldestTick = UINT64_MAX;

        for (int i = 0; i < kMaxVoices; ++i) {
            PersistentVoiceSlot& s = ctx_->voices[i];
            if (!s.voice) {
                if (emptySlot < 0) emptySlot = i;
                continue;
            }
            XAUDIO2_VOICE_STATE vst{};
            s.voice->GetState(&vst, XAUDIO2_VOICE_NOSAMPLESPLAYED);
            if (vst.BuffersQueued == 0) {
                if (s.channels == wfx.nChannels &&
                    s.sampleRate == wfx.nSamplesPerSec &&
                    s.bitsPerSample == wfx.wBitsPerSample) {
                    exactIdle = i;
                    break;
                }
                if (anyIdle < 0) anyIdle = i;
            } else if (s.startedTick < oldestTick) {
                oldestTick = s.startedTick;
                oldestBusy = i;
            }
        }

        if (exactIdle >= 0) return &ctx_->voices[exactIdle];

        const int target = (emptySlot >= 0) ? emptySlot : ((anyIdle >= 0) ? anyIdle : oldestBusy);
        PersistentVoiceSlot& slot = ctx_->voices[target];

        // Reuse existing voice if channel count & bit depth match (just update sample rate)
        if (slot.voice &&
            slot.channels == wfx.nChannels &&
            slot.bitsPerSample == wfx.wBitsPerSample) {
            if (slot.sampleRate != wfx.nSamplesPerSec) {
                guardedStopVoice(slot.voice);
                if (SUCCEEDED(slot.voice->SetSourceSampleRate(wfx.nSamplesPerSec))) {
                    slot.sampleRate = wfx.nSamplesPerSec;
                    return &slot;
                }
            } else {
                return &slot;
            }
        }

        // Otherwise recreate source voice cleanly for the new channel layout (script thread only)
        destroyVoiceSlot(slot);
        IXAudio2SourceVoice* v = nullptr;
        if (FAILED(ctx_->xaudio->CreateSourceVoice(&v, &wfx, 0, 2.0f, nullptr, nullptr, nullptr)) || !v) {
            return nullptr;
        }
        slot.voice         = v;
        slot.channels      = wfx.nChannels;
        slot.sampleRate    = wfx.nSamplesPerSec;
        slot.bitsPerSample = wfx.wBitsPerSample;
        slot.startedTick   = 0;
        return &slot;
    }

    uint32_t nextRand() {
        rngState_ ^= rngState_ << 13;
        rngState_ ^= rngState_ >> 17;
        rngState_ ^= rngState_ << 5;
        return rngState_;
    }

    mutable std::mutex                                     mtx_;
    PersistentXAudioCtx*                                   ctx_            = nullptr;
    uint32_t                                               masterChannels_ = 2;
    std::unordered_map<std::string, std::vector<WavClip>>  categories_;
    std::unordered_map<std::string, size_t>                lastPlayedIdx_;
    size_t                                                 totalClips_     = 0;
    float                                                  volume_         = 0.85f;
    float                                                  moanVolume_     = 1.0f;
    float                                                  sfxVolume_      = 1.0f;
    bool                                                   muted_          = false;
    bool                                                   ready_          = false;
    uint32_t                                               rngState_       = 0x6D2B79F5u;
};

#else  // defined(OSTIM_PENGVIN)

// Native PengVIn spatial 3D WAV engine backed by host->audio.spatial_* (zero external libs).
class AudioEngine {
public:
    static constexpr int kMaxVoices = 16;

    AudioEngine() = default;
    ~AudioEngine() = default;
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool init(const std::string& baseDirUtf8) {
        std::lock_guard<std::mutex> lock(mtx_);
        stopAllLocked();
        categories_.clear();
        lastPlayedIdx_.clear();
        totalClips_ = 0;

        std::string soundsRoot = ostim::pv::normPath(baseDirUtf8);
        while (!soundsRoot.empty() && soundsRoot.back() == '/') soundsRoot.pop_back();
        if (soundsRoot.size() < 7 ||
            _stricmp(soundsRoot.c_str() + soundsRoot.size() - 7, "/sounds") != 0) {
            soundsRoot += "/sounds";
        }

        loadCategoryLocked("moan_f",    soundsRoot + "/actor/moan/female");
        loadCategoryLocked("moan_m",    soundsRoot + "/actor/moan/male");
        loadCategoryLocked("climax_f",  soundsRoot + "/actor/climax/female");
        loadCategoryLocked("climax_m",  soundsRoot + "/actor/climax/male");
        loadCategoryLocked("thrust",    soundsRoot + "/effects/thrust");
        loadCategoryLocked("suck",      soundsRoot + "/effects/suck");
        loadCategoryLocked("suck_stop", soundsRoot + "/effects/suck_stop");
        loadCategoryLocked("spank",     soundsRoot + "/effects/spank");
        loadCategoryLocked("hj",        soundsRoot + "/effects/HJ");

        rngState_ = static_cast<uint32_t>(GetTickCount64() & 0xFFFFFFFFULL) | 1u;
        ready_    = true;
        return true;
    }

    bool init(const std::wstring& baseDir) {
        char buf[MAX_PATH] = {};
        if (!baseDir.empty()) {
            WideCharToMultiByte(CP_UTF8, 0, baseDir.c_str(), -1, buf, sizeof(buf), nullptr, nullptr);
        }
        return init(std::string(buf));
    }

    void shutdown(bool /*processTerminating*/ = false) {
        std::lock_guard<std::mutex> lock(mtx_);
        stopAllLocked();
        ready_ = false;
        categories_.clear();
        lastPlayedIdx_.clear();
        totalClips_ = 0;
    }

    void setVolume(float vol)     { std::lock_guard<std::mutex> lk(mtx_); volume_     = std::clamp(vol, 0.0f, 1.0f); }
    float getVolume() const       { std::lock_guard<std::mutex> lk(mtx_); return volume_; }
    void setMoanVolume(float vol) { std::lock_guard<std::mutex> lk(mtx_); moanVolume_ = std::clamp(vol, 0.0f, 1.0f); }
    float getMoanVolume() const   { std::lock_guard<std::mutex> lk(mtx_); return moanVolume_; }
    void setSfxVolume(float vol)  { std::lock_guard<std::mutex> lk(mtx_); sfxVolume_  = std::clamp(vol, 0.0f, 1.0f); }
    float getSfxVolume() const    { std::lock_guard<std::mutex> lk(mtx_); return sfxVolume_; }
    void setMuted(bool muted)     { std::lock_guard<std::mutex> lk(mtx_); muted_      = muted; }
    bool isMuted() const          { std::lock_guard<std::mutex> lk(mtx_); return muted_; }
    bool isReady() const          { std::lock_guard<std::mutex> lk(mtx_); return ready_; }
    size_t totalClipsLoaded() const { std::lock_guard<std::mutex> lk(mtx_); return totalClips_; }

    void stopAll() {
        std::lock_guard<std::mutex> lock(mtx_);
        stopAllLocked();
    }
    void stop() { stopAll(); }

    bool playCategory(const std::string& cat,
                      Vector3 soundPos,
                      Vector3 camPos,
                      float camYawRad,
                      float pitchScale = 1.0f) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!ready_ || muted_ || volume_ <= 0.001f) return false;

        const bool  isVocal = (cat.rfind("moan", 0) == 0 || cat.rfind("climax", 0) == 0);
        const float catVol  = isVocal ? moanVolume_ : sfxVolume_;
        const float effVol  = std::clamp(volume_ * catVol, 0.0f, 1.0f);
        if (effVol <= 0.001f) return false;

        auto it = categories_.find(cat);
        if (it == categories_.end() || it->second.empty()) return false;
        const auto& clips = it->second;

        size_t idx = nextRand() % clips.size();
        auto lastIt = lastPlayedIdx_.find(cat);
        if (clips.size() > 1 && lastIt != lastPlayedIdx_.end() && lastIt->second == idx) {
            idx = (idx + 1 + (nextRand() % (clips.size() - 1))) % clips.size();
        }
        lastPlayedIdx_[cat] = idx;
        const WavClip& clip = clips[idx];
        if (clip.samples.empty()) return false;

        pv_audio_set_listener(camPos.x, camPos.y, camPos.z, camYawRad);
        const float clampedPitch = std::clamp(std::isfinite(pitchScale) ? pitchScale : 1.0f, 0.5f, 2.0f);
        const uint32_t effRate   = std::max<uint32_t>(8000u, static_cast<uint32_t>(clip.sampleRate * clampedPitch + 0.5f));
        const uint32_t voice     = pv_audio_play_spatial(
            clip.samples.data(), clip.samples.size(), effRate, clip.channels,
            soundPos.x, soundPos.y, soundPos.z, 1.25f, 28.0f, effVol);
        if (voice == 0) return false;

        if (activeVoices_.size() >= kMaxVoices) {
            pv_audio_stop_voice(activeVoices_.front());
            activeVoices_.erase(activeVoices_.begin());
        }
        activeVoices_.push_back(voice);
        return true;
    }

private:
    struct WavClip {
        uint32_t           sampleRate = 44100;
        uint16_t           channels   = 1;
        std::vector<float> samples;
    };

    static bool loadWavFile(const std::string& path, WavClip& out) {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f.is_open()) return false;
        const std::streamsize fileSize = f.tellg();
        if (fileSize < 44 || fileSize > 32 * 1024 * 1024) return false;
        f.seekg(0, std::ios::beg);
        std::vector<uint8_t> buf(static_cast<size_t>(fileSize));
        if (!f.read(reinterpret_cast<char*>(buf.data()), fileSize)) return false;

        if (std::memcmp(buf.data(), "RIFF", 4) != 0 || std::memcmp(buf.data() + 8, "WAVE", 4) != 0) {
            return false;
        }
        uint16_t audioFmt = 0, channels = 0, bitsPerSample = 0;
        uint32_t sampleRate = 0;
        const uint8_t* dataPtr = nullptr;
        uint32_t       dataLen = 0;

        size_t pos = 12;
        while (pos + 8 <= buf.size()) {
            const uint8_t* hdr = buf.data() + pos;
            uint32_t chunkSize = 0;
            std::memcpy(&chunkSize, hdr + 4, 4);
            pos += 8;
            if (pos + chunkSize > buf.size()) break;

            if (std::memcmp(hdr, "fmt ", 4) == 0 && chunkSize >= 16) {
                std::memcpy(&audioFmt,      buf.data() + pos + 0, 2);
                std::memcpy(&channels,      buf.data() + pos + 2, 2);
                std::memcpy(&sampleRate,    buf.data() + pos + 4, 4);
                std::memcpy(&bitsPerSample, buf.data() + pos + 14, 2);
            } else if (std::memcmp(hdr, "data", 4) == 0) {
                dataPtr = buf.data() + pos;
                dataLen = chunkSize;
            }
            pos += chunkSize + (chunkSize & 1u);
        }
        if (!dataPtr || dataLen == 0 || channels == 0 || channels > 2 || sampleRate < 8000) {
            return false;
        }

        out.sampleRate = sampleRate;
        out.channels   = channels;
        out.samples.clear();

        if (audioFmt == 1 && bitsPerSample == 16) {
            const size_t n = dataLen / 2;
            out.samples.resize(n);
            for (size_t i = 0; i < n; ++i) {
                int16_t s = 0;
                std::memcpy(&s, dataPtr + i * 2, 2);
                out.samples[i] = static_cast<float>(s) / 32768.0f;
            }
            return !out.samples.empty();
        }
        if (audioFmt == 1 && bitsPerSample == 8) {
            out.samples.resize(dataLen);
            for (size_t i = 0; i < dataLen; ++i) {
                out.samples[i] = (static_cast<float>(dataPtr[i]) - 128.0f) / 128.0f;
            }
            return !out.samples.empty();
        }
        if (audioFmt == 3 && bitsPerSample == 32) {
            const size_t n = dataLen / 4;
            out.samples.resize(n);
            std::memcpy(out.samples.data(), dataPtr, n * sizeof(float));
            return !out.samples.empty();
        }
        return false;
    }

    void loadCategoryLocked(const std::string& cat, const std::string& dirPath) {
        WIN32_FIND_DATAA fd{};
        const std::string pattern = dirPath + "/*.wav";
        HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        auto& vec = categories_[cat];
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            WavClip clip{};
            if (loadWavFile(dirPath + "/" + fd.cFileName, clip)) {
                vec.push_back(std::move(clip));
                ++totalClips_;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }

    void stopAllLocked() {
        for (uint32_t v : activeVoices_) {
            pv_audio_stop_voice(v);
        }
        activeVoices_.clear();
    }

    uint32_t nextRand() {
        rngState_ ^= rngState_ << 13;
        rngState_ ^= rngState_ >> 17;
        rngState_ ^= rngState_ << 5;
        return rngState_;
    }

    mutable std::mutex                                    mtx_;
    std::unordered_map<std::string, std::vector<WavClip>> categories_;
    std::unordered_map<std::string, size_t>               lastPlayedIdx_;
    std::vector<uint32_t>                                 activeVoices_;
    size_t                                                totalClips_ = 0;
    float                                                 volume_     = 0.85f;
    float                                                 moanVolume_ = 1.0f;
    float                                                 sfxVolume_  = 1.0f;
    bool                                                  muted_      = false;
    bool                                                  ready_      = false;
    uint32_t                                              rngState_   = 0x6D2B79F5u;
};

#endif  // OSTIM_PENGVIN

}  // namespace ostim
