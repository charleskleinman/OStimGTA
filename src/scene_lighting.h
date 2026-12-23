// src/scene_lighting.h — OStimGTA AutoLight (FaceLight / RimLight / SceneFill)
// & Studio Lighting Toolkit (up to 3 custom placeable scene lights).
//
// Inspired by TMS_OStimAutoLight & Skyrim Lighting Toolkits, built natively for
// GTA VI (1.0.2.1 / ViceHook) via GRAPHICS::DRAW_LIGHT_WITH_RANGE, CLOCK, and
// INTERIOR natives.
//
// Pure-math core (`ostim::light_math`) can be compiled standalone with
// `#define OSTIM_LIGHT_MATH_ONLY` for deterministic unit tests.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ostim {

namespace light_math {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
};

inline bool isFinite(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline float length(const Vec3& v) {
    return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

inline Vec3 normalizeOr(const Vec3& v, const Vec3& fallback) {
    const float l = length(v);
    if (!std::isfinite(l) || l < 1e-5f) return fallback;
    return {v.x / l, v.y / l, v.z / l};
}

inline float dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}

inline float smoothstep01(float x) {
    const float u = std::clamp(x, 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}

enum class AutoLightMode : int {
    Off      = 0,
    Auto     = 1,
    AlwaysOn = 2,
    COUNT    = 3
};

enum class LightColorPreset : int {
    Neutral    = 0,  // 5600K soft daylight studio
    WarmSunset = 1,  // 3200K warm golden hour
    ViceNeon   = 2,  // Vice City pink key + cyan rim
    Moonlight  = 3,  // 7200K cool moonlight
    Candle     = 4,  // 2400K intimate warm candle
    COUNT      = 5
};

struct RgbColor {
    int r = 255;
    int g = 248;
    int b = 238;
};

struct PresetPalette {
    RgbColor key;
    RgbColor rim;
    RgbColor fill;
};

inline LightColorPreset clampPreset(int raw) {
    if (raw < 0 || raw >= static_cast<int>(LightColorPreset::COUNT)) {
        return LightColorPreset::Neutral;
    }
    return static_cast<LightColorPreset>(raw);
}

inline AutoLightMode clampMode(int raw) {
    if (raw < 0 || raw >= static_cast<int>(AutoLightMode::COUNT)) {
        return AutoLightMode::Auto;
    }
    return static_cast<AutoLightMode>(raw);
}

inline PresetPalette paletteForPreset(LightColorPreset preset) {
    switch (preset) {
        case LightColorPreset::WarmSunset:
            return {{255, 198, 146}, {255, 152, 118}, {255, 186, 134}};
        case LightColorPreset::ViceNeon:
            return {{255, 110, 215}, {64, 236, 255}, {196, 128, 255}};
        case LightColorPreset::Moonlight:
            return {{182, 212, 255}, {140, 190, 255}, {168, 196, 242}};
        case LightColorPreset::Candle:
            return {{255, 166, 94}, {255, 132, 72}, {255, 156, 86}};
        case LightColorPreset::Neutral:
        default:
            return {{255, 250, 244}, {235, 244, 255}, {255, 246, 238}};
    }
}

// Computes smooth 0..1 ambient darkness factor from GTA clock and interior status.
//   - Outdoor midday (07:30..18:30): 0.0 (no extra fill needed under bright Vice City sun)
//   - Dawn (05:30..07:30) / Dusk (18:30..20:30): smooth S-curve transition
//   - Night (20:30..05:30): 1.0
//   - Interior rooms: at least 0.78 even at midday
//   - Shaded / covered outdoor collision (!isOutsideCollision): at least 0.48
inline float computeAutoDarkness(int hour, int minute, bool isInterior, bool isOutsideCollision) {
    const int hClamped = std::clamp(hour, 0, 23);
    const int mClamped = std::clamp(minute, 0, 59);
    const float h = static_cast<float>(hClamped) + static_cast<float>(mClamped) / 60.0f;

    float timeDark = 0.0f;
    if (h >= 20.5f || h < 5.5f) {
        timeDark = 1.0f;
    } else if (h >= 5.5f && h < 7.5f) {
        timeDark = 1.0f - smoothstep01((h - 5.5f) / 2.0f);
    } else if (h >= 18.5f && h < 20.5f) {
        timeDark = smoothstep01((h - 18.5f) / 2.0f);
    } else {
        timeDark = 0.0f;
    }

    float dark = timeDark;
    if (isInterior) {
        dark = std::max(dark, 0.78f);
    } else if (!isOutsideCollision) {
        dark = std::max(dark, 0.48f);
    }
    return std::clamp(dark, 0.0f, 1.0f);
}

struct LightSample {
    Vec3     pos{};
    RgbColor color{};
    float    range     = 4.0f;
    float    intensity = 0.0f;
    bool     enabled   = false;
};

struct AutoLightRig {
    LightSample faceKey{};
    LightSample rimBack{};
    LightSample sceneFill{};
};

struct RigInput {
    Vec3             focusEye{};
    Vec3             focusFwd{0.0f, 1.0f, 0.0f};
    bool             hasFocusFace      = false;
    Vec3             sceneMidHip{};
    Vec3             sceneCenter{};
    Vec3             camPos{};
    Vec3             camFwd{0.0f, 1.0f, 0.0f};
    bool             hasCam            = false;
    LightColorPreset preset            = LightColorPreset::Neutral;
    float            masterFactor      = 1.0f;   // 0..1 (smoothed darkness or 1.0 in AlwaysOn)
    float            intensity         = 1.35f;  // user brightness 0.2..4.0
    float            range             = 4.5f;   // user radius 1.5..12.0m
    float            rimStrength       = 0.75f;  // 0.0..2.0
    bool             enableCrotchFill  = true;
};

// Computes a studio-grade 3-point rig (FaceLight key, RimLight hair/edge, CrotchLight/SceneFill)
// anchored to the active actor pose and oriented smoothly toward the viewer camera.
inline AutoLightRig computeAutoLightRig(const RigInput& in) {
    AutoLightRig rig{};
    const float master = std::isfinite(in.masterFactor) ? std::clamp(in.masterFactor, 0.0f, 1.0f) : 0.0f;
    const float baseInt = std::isfinite(in.intensity) ? std::clamp(in.intensity, 0.0f, 4.0f) : 0.0f;
    const float baseRng = std::isfinite(in.range) ? std::clamp(in.range, 1.0f, 15.0f) : 4.5f;
    const float rimStr  = std::isfinite(in.rimStrength) ? std::clamp(in.rimStrength, 0.0f, 2.0f) : 0.0f;

    if (master <= 0.01f || baseInt <= 0.01f) {
        return rig;
    }

    const PresetPalette pal = paletteForPreset(in.preset);
    const Vec3 up{0.0f, 0.0f, 1.0f};

    const Vec3 faceAnchor = in.hasFocusFace && isFinite(in.focusEye)
                                ? in.focusEye
                                : (isFinite(in.sceneCenter) ? (in.sceneCenter + Vec3{0.0f, 0.0f, 0.55f}) : Vec3{});

    // Horizontal forward direction from face toward front/camera (3/4 portrait sculpting)
    Vec3 faceFwdH = in.hasFocusFace && isFinite(in.focusFwd)
                        ? normalizeOr({in.focusFwd.x, in.focusFwd.y, 0.0f}, {0.0f, 1.0f, 0.0f})
                        : Vec3{0.0f, 1.0f, 0.0f};

    Vec3 toCamH = faceFwdH;
    if (in.hasCam && isFinite(in.camPos)) {
        const Vec3 delta = in.camPos - faceAnchor;
        toCamH = normalizeOr({delta.x, delta.y, 0.0f}, faceFwdH);
    }

    // Blend face forward with camera direction so the key light always sculpts the visible cheek
    // (when viewing from behind, favor camera side gently so face/back still get clean exposure).
    const float frontDot = dot(faceFwdH, toCamH);
    const float camWeight = (frontDot >= 0.0f) ? 0.42f : 0.72f;
    const Vec3 keyFwdH = normalizeOr(faceFwdH * (1.0f - camWeight) + toCamH * camWeight, toCamH);
    const Vec3 keyRight = normalizeOr(cross(keyFwdH, up), {1.0f, 0.0f, 0.0f});

    // 1. FaceLight (Key): 0.78m front, +0.26m side, +0.24m above eyes
    rig.faceKey.enabled   = true;
    rig.faceKey.pos       = faceAnchor + keyFwdH * 0.78f + keyRight * 0.26f + up * 0.24f;
    rig.faceKey.color     = pal.key;
    rig.faceKey.range     = baseRng;
    rig.faceKey.intensity = baseInt * master;

    // 2. RimLight (Back/Hair separation): -0.84m behind, -0.24m opposite side, +0.46m above eyes
    if (rimStr > 0.02f) {
        rig.rimBack.enabled   = true;
        rig.rimBack.pos       = faceAnchor - keyFwdH * 0.84f - keyRight * 0.24f + up * 0.46f;
        rig.rimBack.color     = pal.rim;
        rig.rimBack.range     = std::max(1.5f, baseRng * 0.88f);
        rig.rimBack.intensity = baseInt * rimStr * 0.72f * master;
    }

    // 3. Intimate / Scene Fill (CrotchLight): anchored near scene hip midpoint, offset toward camera
    if (in.enableCrotchFill) {
        const Vec3 hipAnchor = isFinite(in.sceneMidHip) ? in.sceneMidHip : in.sceneCenter;
        Vec3 fillDir = keyFwdH;
        if (in.hasCam && isFinite(in.camPos)) {
            const Vec3 d = in.camPos - hipAnchor;
            fillDir = normalizeOr({d.x, d.y, 0.0f}, keyFwdH);
        }
        rig.sceneFill.enabled   = true;
        rig.sceneFill.pos       = hipAnchor + fillDir * 0.56f + up * 0.16f;
        rig.sceneFill.color     = pal.fill;
        rig.sceneFill.range     = std::max(1.8f, baseRng * 0.65f);
        rig.sceneFill.intensity = baseInt * 0.58f * master;
    }

    return rig;
}

static constexpr int kMaxCustomLights = 3;

struct CustomLightSlot {
    bool             enabled   = false;
    Vec3             pos{};
    LightColorPreset preset    = LightColorPreset::Neutral;
    float            intensity = 1.60f;
    float            range     = 5.0f;
};

}  // namespace light_math

#ifndef OSTIM_LIGHT_MATH_ONLY

#include "cinematic_cam.h"
#include "config.h"
#include "natives.h"

class SceneLighting {
public:
    static constexpr int kMaxCustomLights = light_math::kMaxCustomLights;

    void applyConfig(const OStimConfig& cfg) {
        mode_        = light_math::clampMode(cfg.autoLightMode);
        preset_      = light_math::clampPreset(cfg.autoLightPreset);
        intensity_   = std::clamp(cfg.autoLightIntensity, 0.2f, 4.0f);
        range_       = std::clamp(cfg.autoLightRange, 1.5f, 12.0f);
        rimStrength_ = std::clamp(cfg.autoLightRimStrength, 0.0f, 2.0f);
        crotchFill_  = cfg.autoLightCrotchFill;
    }

    void writeToConfig(OStimConfig& cfg) const {
        cfg.autoLightMode        = static_cast<int>(mode_);
        cfg.autoLightPreset      = static_cast<int>(preset_);
        cfg.autoLightIntensity   = intensity_;
        cfg.autoLightRange       = range_;
        cfg.autoLightRimStrength = rimStrength_;
        cfg.autoLightCrotchFill  = crotchFill_;
    }

    light_math::AutoLightMode mode() const { return mode_; }
    light_math::LightColorPreset preset() const { return preset_; }
    float intensity() const { return intensity_; }
    float range() const { return range_; }
    float rimStrength() const { return rimStrength_; }
    bool crotchFill() const { return crotchFill_; }
    float smoothedDarkness() const { return smoothedDarkness_; }
    bool lastInterior() const { return lastInterior_; }
    int lastHour() const { return lastHour_; }
    int activeLightCount() const { return activeLightCount_; }

    void setMode(light_math::AutoLightMode m) { mode_ = m; }
    void cycleMode() {
        mode_ = static_cast<light_math::AutoLightMode>(
            (static_cast<int>(mode_) + 1) % static_cast<int>(light_math::AutoLightMode::COUNT));
    }
    void setPreset(light_math::LightColorPreset p) { preset_ = p; }
    void stepPreset(int delta) {
        const int n = static_cast<int>(light_math::LightColorPreset::COUNT);
        preset_ = static_cast<light_math::LightColorPreset>((static_cast<int>(preset_) + delta + n) % n);
    }
    void setIntensity(float v) { intensity_ = std::clamp(v, 0.2f, 4.0f); }
    void setRange(float v) { range_ = std::clamp(v, 1.5f, 12.0f); }
    void setRimStrength(float v) { rimStrength_ = std::clamp(v, 0.0f, 2.0f); }
    void setCrotchFill(bool v) { crotchFill_ = v; }

    const light_math::CustomLightSlot& customLight(int idx) const {
        return custom_[std::clamp(idx, 0, kMaxCustomLights - 1)];
    }
    light_math::CustomLightSlot& customLightMut(int idx) {
        return custom_[std::clamp(idx, 0, kMaxCustomLights - 1)];
    }

    void toggleCustomLight(int idx) {
        if (idx < 0 || idx >= kMaxCustomLights) return;
        custom_[idx].enabled = !custom_[idx].enabled;
    }

    void placeCustomLightAt(int idx, Vector3 pos) {
        if (idx < 0 || idx >= kMaxCustomLights) return;
        if (!std::isfinite(pos.x + pos.y + pos.z)) return;
        custom_[idx].pos     = {pos.x, pos.y, pos.z};
        custom_[idx].enabled = true;
    }

    void snapCustomLightToFace(int idx, const cine_math::ShotContext& ctx, int preferredActorIdx = -1) {
        if (idx < 0 || idx >= kMaxCustomLights) return;
        const int aIdx = pickFocusActorIndex(ctx, preferredActorIdx);
        light_math::Vec3 p{ctx.sceneCenter.x, ctx.sceneCenter.y, ctx.sceneCenter.z + 0.75f};
        if (aIdx >= 0 && aIdx < ctx.actorCount && ctx.actors[aIdx].valid) {
            const auto& a = ctx.actors[aIdx];
            const light_math::Vec3 fwd = light_math::normalizeOr(
                {a.faceFwd.x, a.faceFwd.y, 0.0f}, {0.0f, 1.0f, 0.0f});
            p = light_math::Vec3{a.eyePos.x, a.eyePos.y, a.eyePos.z} + fwd * 0.75f + light_math::Vec3{0.0f, 0.0f, 0.22f};
        }
        custom_[idx].pos     = p;
        custom_[idx].enabled = true;
    }

    void snapCustomLightToCenter(int idx, const cine_math::ShotContext& ctx) {
        if (idx < 0 || idx >= kMaxCustomLights) return;
        custom_[idx].pos     = {ctx.sceneCenter.x, ctx.sceneCenter.y, ctx.sceneCenter.z + 0.95f};
        custom_[idx].enabled = true;
    }

    void resetCustomLights() {
        for (int i = 0; i < kMaxCustomLights; ++i) {
            custom_[i] = light_math::CustomLightSlot{};
        }
    }

    void resetOnSceneEnd() {
        smoothedDarkness_ = 0.0f;
        activeLightCount_ = 0;
        envPollTimer_     = 1.0f;
        // Disable placed scene-local lights when scene ends so lights aren't left behind in world
        for (int i = 0; i < kMaxCustomLights; ++i) {
            custom_[i].enabled = false;
        }
    }

    // Call once per scriptMain frame while a scene is active (or PhotoMode studio is open).
    void tick(float dtSec,
              const cine_math::ShotContext& ctx,
              Vector3 camPos,
              Vector3 camFwd,
              bool hasCam,
              Ped focusPed,
              int preferredActorIdx = -1) {
        activeLightCount_ = 0;
        const float dt = std::clamp(dtSec, 0.0f, 0.25f);

        // 1. Poll time-of-day & interior state at ~4 Hz (zero spam, crisp responsiveness)
        envPollTimer_ += dt;
        if (envPollTimer_ >= 0.25f) {
            envPollTimer_ = 0.0f;
            int h = 12, m = 0;
            if (nat::getClockTimeSafe(h, m)) {
                lastHour_   = h;
                lastMinute_ = m;
            }
            bool outsideCol = true;
            const Vector3 probe{ctx.sceneCenter.x, ctx.sceneCenter.y, ctx.sceneCenter.z + 0.4f};
            lastInterior_ = nat::isEntityOrCoordsInterior(focusPed, probe, outsideCol);
            lastOutsideCol_ = outsideCol;
        }

        // 2. Smooth darkness fade (prevents harsh light popping at dawn/dusk or toggle)
        float targetMaster = 0.0f;
        if (mode_ == light_math::AutoLightMode::AlwaysOn) {
            targetMaster = 1.0f;
        } else if (mode_ == light_math::AutoLightMode::Auto) {
            targetMaster = light_math::computeAutoDarkness(lastHour_, lastMinute_, lastInterior_, lastOutsideCol_);
        }
        const float alpha = (dt > 1e-4f) ? (1.0f - std::exp(-dt * 4.5f)) : 1.0f;
        smoothedDarkness_ += (targetMaster - smoothedDarkness_) * alpha;
        if (targetMaster == 0.0f && smoothedDarkness_ < 0.005f) {
            smoothedDarkness_ = 0.0f;
        }

        // 3. Emit AutoLight studio rig (FaceLight + RimLight + optional CrotchLight)
        if (smoothedDarkness_ > 0.01f && intensity_ > 0.01f) {
            light_math::RigInput in{};
            in.sceneCenter      = {ctx.sceneCenter.x, ctx.sceneCenter.y, ctx.sceneCenter.z};
            in.sceneMidHip      = computeMidHip(ctx);
            in.camPos           = {camPos.x, camPos.y, camPos.z};
            in.camFwd           = {camFwd.x, camFwd.y, camFwd.z};
            in.hasCam           = hasCam;
            in.preset           = preset_;
            in.masterFactor     = smoothedDarkness_;
            in.intensity        = intensity_;
            in.range            = range_;
            in.rimStrength      = rimStrength_;
            in.enableCrotchFill = crotchFill_;

            const int fIdx = pickFocusActorIndex(ctx, preferredActorIdx);
            if (fIdx >= 0 && fIdx < ctx.actorCount && ctx.actors[fIdx].valid) {
                const auto& a = ctx.actors[fIdx];
                in.hasFocusFace = true;
                in.focusEye     = {a.eyePos.x, a.eyePos.y, a.eyePos.z};
                in.focusFwd     = {a.faceFwd.x, a.faceFwd.y, a.faceFwd.z};
            }

            const light_math::AutoLightRig rig = light_math::computeAutoLightRig(in);
            emitSample(rig.faceKey);
            emitSample(rig.rimBack);
            emitSample(rig.sceneFill);
        }

        // 4. Emit up to 3 user-placed Custom Studio Lights (Lighting Toolkit)
        for (int i = 0; i < kMaxCustomLights; ++i) {
            const auto& cl = custom_[i];
            if (!cl.enabled || cl.intensity <= 0.01f || !light_math::isFinite(cl.pos)) continue;
            const auto pal = light_math::paletteForPreset(cl.preset);
            if (nat::drawLightWithRange(Vector3{cl.pos.x, cl.pos.y, cl.pos.z},
                                        pal.key.r, pal.key.g, pal.key.b,
                                        cl.range, cl.intensity)) {
                ++activeLightCount_;
            }
        }
    }

private:
    static int pickFocusActorIndex(const cine_math::ShotContext& ctx, int preferredIdx) {
        if (preferredIdx >= 0 && preferredIdx < ctx.actorCount && ctx.actors[preferredIdx].valid) {
            return preferredIdx;
        }
        if (ctx.anyClimax && ctx.climaxActorIdx >= 0 && ctx.climaxActorIdx < ctx.actorCount &&
            ctx.actors[ctx.climaxActorIdx].valid) {
            return ctx.climaxActorIdx;
        }
        // Prefer female partner for portrait FaceLight, else first valid actor
        for (int i = 0; i < ctx.actorCount; ++i) {
            if (ctx.actors[i].valid && ctx.actors[i].isFemale) return i;
        }
        for (int i = 0; i < ctx.actorCount; ++i) {
            if (ctx.actors[i].valid) return i;
        }
        return -1;
    }

    static light_math::Vec3 computeMidHip(const cine_math::ShotContext& ctx) {
        light_math::Vec3 sum{};
        int count = 0;
        for (int i = 0; i < ctx.actorCount; ++i) {
            if (!ctx.actors[i].valid) continue;
            sum.x += ctx.actors[i].hipPos.x;
            sum.y += ctx.actors[i].hipPos.y;
            sum.z += ctx.actors[i].hipPos.z;
            ++count;
        }
        if (count <= 0) {
            return {ctx.sceneCenter.x, ctx.sceneCenter.y, ctx.sceneCenter.z + 0.1f};
        }
        const float inv = 1.0f / static_cast<float>(count);
        return {sum.x * inv, sum.y * inv, sum.z * inv};
    }

    void emitSample(const light_math::LightSample& s) {
        if (!s.enabled || s.intensity <= 0.005f) return;
        if (nat::drawLightWithRange(Vector3{s.pos.x, s.pos.y, s.pos.z},
                                    s.color.r, s.color.g, s.color.b,
                                    s.range, s.intensity)) {
            ++activeLightCount_;
        }
    }

    light_math::AutoLightMode    mode_             = light_math::AutoLightMode::Auto;
    light_math::LightColorPreset preset_           = light_math::LightColorPreset::Neutral;
    float                        intensity_        = 1.35f;
    float                        range_            = 4.5f;
    float                        rimStrength_      = 0.75f;
    bool                         crotchFill_       = true;
    light_math::CustomLightSlot  custom_[kMaxCustomLights]{};

    float                        smoothedDarkness_ = 0.0f;
    float                        envPollTimer_     = 1.0f;
    int                          lastHour_         = 12;
    int                          lastMinute_       = 0;
    bool                         lastInterior_     = false;
    bool                         lastOutsideCol_   = true;
    int                          activeLightCount_ = 0;
};

#endif  // OSTIM_LIGHT_MATH_ONLY

}  // namespace ostim
