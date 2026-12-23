// src/freecam.h — Detached FreeFly + Orbit camera for GTA VI (1.0.2.1 / VODKA / ViceHook).
// Modeled on proven Kerosene/src/freecam.cpp + Kerosene/src/game.cpp:learnRotationUnits.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "hook_stub.h"
#include "natives.h"

namespace ostim {

class FreeCam {
public:
    static constexpr float kPi      = 3.14159265358979323846f;
    static constexpr float kDeg2Rad = kPi / 180.0f;
    static constexpr float kRad2Deg = 180.0f / kPi;

    static constexpr float kMinSpeed  = 0.5f;
    static constexpr float kMaxSpeed  = 15.0f;
    static constexpr float kMinFov    = 20.0f;
    static constexpr float kMaxFov    = 100.0f;
    static constexpr float kMinRadius    = 0.65f;
    static constexpr float kMaxRadius    = 12.0f;
    static constexpr float kMaxOrbitElev = 89.8f * kDeg2Rad;

    // Dynamically learns whether GET_GAMEPLAY_CAM_ROT / SET_CAM_ROT use degrees or radians
    // by comparing the gameplay camera look vector against the vector from camera to player
    // (identical voting logic to Kerosene/src/game.cpp:learnRotationUnits).
    void learnRotationUnits() {
        if (rotUnits_ != 0) return;
        if (active_) return;  // Only sample while the gameplay camera is rendering

        const Ped player = nat::playerPedId();
        if (!player.valid() || !nat::doesEntityExist(player)) return;

        const Vector3 camPos = nat::getGameplayCamCoord();
        const Vector3 rot    = nat::getGameplayCamRot(2);
        if (!std::isfinite(camPos.x + camPos.y + camPos.z + rot.x + rot.y + rot.z)) return;

        // Instant fast-path: any pitch > ~pi or yaw > ~2*pi must be degrees.
        if (std::fabs(rot.x) > 3.2f || std::fabs(rot.y) > 6.4f || std::fabs(rot.z) > 6.4f) {
            rotUnits_ = 1;  // degrees
            return;
        }

        Vector3 tgt = nat::getEntityCoords(player, false);
        tgt.z += 0.4f;
        const Vector3 d = normalize3(Vector3{tgt.x - camPos.x, tgt.y - camPos.y, tgt.z - camPos.z});
        const float dd  = dot3(dirFromRot(rot, true), d);
        const float dr  = dot3(dirFromRot(rot, false), d);
        if (std::fabs(dd - dr) < 0.4f) return;

        if (dd > 0.8f && dd > dr) ++degVotes_;
        if (dr > 0.8f && dr > dd) ++radVotes_;

        if (degVotes_ >= 12 && degVotes_ > radVotes_ * 4) {
            rotUnits_ = 1;  // degrees
        } else if (radVotes_ >= 12 && radVotes_ > degVotes_ * 4) {
            rotUnits_ = 2;  // radians
        }
    }

    // Default on GTA VI 1.0.2.1 is radians when rotUnits_ == 0 (matches Kerosene Spooner).
    bool rotIsDegrees() const { return rotUnits_ == 1; }
    bool rotUnitsKnown() const { return rotUnits_ != 0; }

    void ensureRotationUnits() {
        if (rotUnits_ != 0) return;
        learnRotationUnits();
        if (rotUnits_ == 0) {
            const Vector3 gpRot = nat::getGameplayCamRot(2);
            if (std::isfinite(gpRot.x + gpRot.z) &&
                (std::fabs(gpRot.x) > 3.2f || std::fabs(gpRot.z) > 6.4f)) {
                rotUnits_ = 1;  // degrees
            } else {
                rotUnits_ = 2;  // radians (GTA VI 1.0.2.1)
            }
        }
    }

    bool enable(Vector3 sceneCenter, float initialYawRad) {
        if (active_) {
            disable();
        }

        // One last opportunistic rotation-unit check before switching to script cam
        learnRotationUnits();
        if (rotUnits_ == 0) {
            const Vector3 gpRot = nat::getGameplayCamRot(2);
            if (std::isfinite(gpRot.x + gpRot.z) &&
                (std::fabs(gpRot.x) > 3.2f || std::fabs(gpRot.z) > 6.4f)) {
                rotUnits_ = 1;  // degrees
            } else {
                rotUnits_ = 2;  // radians (GTA VI 1.0.2.1)
            }
        }

        // Start in Orbit mode framed nicely toward sceneCenter
        orbit_            = true;
        rollRad_          = 0.0f;
        orbitPivotZ_      = 0.85f;
        orbitRadius_      = 2.35f;
        orbitRadiusTgt_   = orbitRadius_;
        orbitElevation_   = 0.14f;
        orbitElevTgt_     = orbitElevation_;
        // Place camera slightly in front-side of the scene facing inward
        orbitAzimuth_     = wrapPi(initialYawRad + kPi + 0.35f);
        orbitAzimuthTgt_  = orbitAzimuth_;

        updateOrbitPose(sceneCenter, 1.0f);

        // Prepare candidate camera type hashes (same order as Kerosene)
        candidates_[0]  = joaat("DEFAULT_SCRIPTED_CAMERA");
        candidates_[1]  = joaat("DEFAULT_SCRIPTED_FLY_CAMERA");
        candidateIdx_        = 0;
        verified_            = false;
        haveGpRot_           = false;
        haveCursor_          = false;
        gpStaticFrames_      = 0;
        gpPitchStaticFrames_ = 0;

        if (!tryNextCandidate()) {
            disable();
            return false;
        }

        active_ = true;
        ++initSerial_;
        nat::setFocusPosAndVel(camPos_, Vector3{0.0f, 0.0f, 0.0f});
        hooks::kb_filter::setMode(hooks::kb_filter::getMode() | hooks::kb_filter::FilterMode::FreeCamKeys);
        return true;
    }

    // Seamless PhotoMode handoff: activates FreeCam inheriting the exact live camera pose/FOV/roll
    // without jumping away from the current shot.
    bool enableFromPose(Vector3 pos, float yawRad, float pitchRad, float rollRad,
                        float fovDeg, Vector3 sceneCenter) {
        if (active_) {
            disable();
        }
        ensureRotationUnits();

        orbit_       = false;
        lastCenter_  = sceneCenter;
        camPos_      = std::isfinite(pos.x + pos.y + pos.z) ? pos : sceneCenter;
        yawRad_      = std::isfinite(yawRad) ? wrapPi(yawRad) : 0.0f;
        pitchRad_    = std::isfinite(pitchRad) ? std::clamp(pitchRad, -89.5f * kDeg2Rad, 89.5f * kDeg2Rad) : 0.0f;
        rollRad_     = std::isfinite(rollRad) ? std::clamp(rollRad, -45.0f * kDeg2Rad, 45.0f * kDeg2Rad) : 0.0f;
        fov_         = std::isfinite(fovDeg) ? std::clamp(fovDeg, kMinFov, kMaxFov) : 55.0f;

        // Initialize orbit parameters coherently in case the user toggles Orbit mode later
        const Vector3 pivot{sceneCenter.x, sceneCenter.y, sceneCenter.z + orbitPivotZ_};
        const float dx = camPos_.x - pivot.x;
        const float dy = camPos_.y - pivot.y;
        const float dz = camPos_.z - pivot.z;
        const float horiz = std::sqrt(dx * dx + dy * dy);
        const float r = std::sqrt(horiz * horiz + dz * dz);
        orbitRadius_     = std::clamp(r, kMinRadius, kMaxRadius);
        orbitRadiusTgt_  = orbitRadius_;
        orbitElevation_  = std::clamp(std::atan2(dz, std::max(horiz, 0.01f)), -89.8f * kDeg2Rad, 89.8f * kDeg2Rad);
        orbitElevTgt_    = orbitElevation_;
        orbitAzimuth_    = std::atan2(-dx, dy);
        orbitAzimuthTgt_ = orbitAzimuth_;

        candidates_[0]       = joaat("DEFAULT_SCRIPTED_CAMERA");
        candidates_[1]       = joaat("DEFAULT_SCRIPTED_FLY_CAMERA");
        candidateIdx_        = 0;
        verified_            = false;
        haveGpRot_           = false;
        haveCursor_          = false;
        gpStaticFrames_      = 0;
        gpPitchStaticFrames_ = 0;

        if (!tryNextCandidate()) {
            disable();
            return false;
        }

        active_ = true;
        ++initSerial_;
        nat::setFocusPosAndVel(camPos_, Vector3{0.0f, 0.0f, 0.0f});
        hooks::kb_filter::setMode(hooks::kb_filter::getMode() | hooks::kb_filter::FilterMode::FreeCamKeys);
        return true;
    }

    void disable() {
        destroyScriptCam();
        nat::clearFocus();
        const uint32_t curMask = static_cast<uint32_t>(hooks::kb_filter::getMode());
        const uint32_t nextMask = curMask & ~static_cast<uint32_t>(hooks::kb_filter::FilterMode::FreeCamKeys);
        hooks::kb_filter::setMode(static_cast<hooks::kb_filter::FilterMode>(nextMask));
        active_              = false;
        verified_            = false;
        haveGpRot_           = false;
        haveCursor_          = false;
        gpStaticFrames_      = 0;
        gpPitchStaticFrames_ = 0;
        rollRad_             = 0.0f;
    }

    void onWheelDelta(int wheelDelta) {
        if (!active_ || wheelDelta == 0) return;
        const float notches = std::clamp(static_cast<float>(wheelDelta) / 120.0f, -6.0f, 6.0f);
        if (orbit_) {
            orbitRadiusTgt_ = std::clamp(orbitRadiusTgt_ * std::pow(0.86f, notches), kMinRadius, kMaxRadius);
        } else {
            const float cp = std::cos(pitchRad_);
            const float sp = std::sin(pitchRad_);
            const float cy = std::cos(yawRad_);
            const float sy = std::sin(yawRad_);
            const Vector3 fwd{-sy * cp, cy * cp, sp};
            const float step = notches * 0.45f;
            camPos_.x += fwd.x * step;
            camPos_.y += fwd.y * step;
            camPos_.z += fwd.z * step;
        }
    }

    void tick(float dtSec, const Vector3& sceneCenter, bool allowLookInput, bool allowMoveInput,
              bool allowArrowLook, bool allowQE = true, bool perFrameHookActive = false) {
        if (!active_) {
            learnRotationUnits();
            return;
        }

        const float dt = std::clamp(dtSec, 0.0005f, 0.10f);

        // Ensure FreeCamKeys bit is set in keyboard filter without clobbering MenuKeys
        if (allowMoveInput &&
            !hooks::kb_filter::hasMode(hooks::kb_filter::getMode(), hooks::kb_filter::FilterMode::FreeCamKeys)) {
            hooks::kb_filter::setMode(hooks::kb_filter::getMode() | hooks::kb_filter::FilterMode::FreeCamKeys);
        }

        if (perFrameHookActive) {
            lastCenter_ = sceneCenter;
            nat::setFocusPosAndVel(camPos_, Vector3{0.0f, 0.0f, 0.0f});
            if (!verified_ && GetTickCount64() >= verifyAtTick_) {
                const Vector3 renderedPos = nat::getFinalRenderedCamCoord();
                const bool renders = nat::isCamRendering(cam_) || (dist3(renderedPos, camPos_) < 2.0f);
                if (renders) {
                    verified_ = true;
                } else {
                    destroyScriptCam();
                    if (!tryNextCandidate()) {
                        disable();
                        return;
                    }
                    ++initSerial_;
                }
            }
            return;
        }

        // ---- 1. Mouse look (primary: gameplay cam rot deltas; fallback: GetCursorPos) ----
        float dYawRad   = 0.0f;
        float dPitchRad = 0.0f;

        const Vector3 gpRot = nat::getGameplayCamRot(2);
        if (rotUnits_ == 0 && std::isfinite(gpRot.x + gpRot.z)) {
            rotUnits_ = (std::fabs(gpRot.x) > 3.2f || std::fabs(gpRot.z) > 6.4f) ? 1 : 2;
        }
        bool gpYawMoved   = false;
        bool gpPitchMoved = false;
        if (haveGpRot_ && std::isfinite(gpRot.x + gpRot.z)) {
            const float rawDYaw   = wrap180(toDeg(gpRot.z) - toDeg(lastGpRot_.z));
            const float rawDPitch = toDeg(gpRot.x) - toDeg(lastGpRot_.x);
            if (std::fabs(rawDYaw) > 1e-4f) {
                gpYawMoved      = true;
                gpStaticFrames_ = 0;
                if (allowLookInput) {
                    dYawRad += rawDYaw * kDeg2Rad;
                }
            } else if (gpStaticFrames_ < 100) {
                ++gpStaticFrames_;
            }
            if (std::fabs(rawDPitch) > 1e-4f) {
                gpPitchMoved         = true;
                gpPitchStaticFrames_ = 0;
                if (allowLookInput) {
                    dPitchRad += rawDPitch * kDeg2Rad;
                }
            } else if (gpPitchStaticFrames_ < 100) {
                ++gpPitchStaticFrames_;
            }
        }
        lastGpRot_ = gpRot;
        haveGpRot_ = true;

        // Cursor fallback when gameplay cam rotation is locked/frozen or hits its built-in pitch cap
        // Raw mouse motion (Raw Input hook): works past the gameplay camera's pitch limit and with a centred cursor.
        int rawDx = 0, rawDy = 0;
        hooks::kb_filter::consumeRawMouse(rawDx, rawDy);
        const ULONGLONG rawAt  = hooks::kb_filter::g_lastRawMoveMs.load(std::memory_order_relaxed);
        const bool      rawLive = rawAt != 0 && GetTickCount64() - rawAt < 2000ULL;

        POINT pt{};
        if (GetCursorPos(&pt)) {
            const bool needYawFallback   = !gpYawMoved && gpStaticFrames_ >= 6;
            const bool needPitchFallback = !gpPitchMoved && gpPitchStaticFrames_ >= 2;
            if (rawLive && allowLookInput) {
                constexpr float kRawRadPerCount = 0.0032f;
                if (needYawFallback && std::abs(rawDx) < 2000) dYawRad -= static_cast<float>(rawDx) * kRawRadPerCount;
                if (needPitchFallback && std::abs(rawDy) < 2000) dPitchRad -= static_cast<float>(rawDy) * kRawRadPerCount;
            } else if (haveCursor_ && (needYawFallback || needPitchFallback) && allowLookInput) {
                const int dx = pt.x - lastCursor_.x;
                const int dy = pt.y - lastCursor_.y;
                if ((dx != 0 || dy != 0) && std::abs(dx) < 350 && std::abs(dy) < 350) {
                    // Only apply cursor fallback when our game process window is foreground
                    HWND fg = GetForegroundWindow();
                    DWORD fgPid = 0;
                    const bool focused = (fg != nullptr &&
                                          GetWindowThreadProcessId(fg, &fgPid) != 0 &&
                                          fgPid == GetCurrentProcessId());
                    if (focused) {
                        constexpr float kMouseRadPerPx = 0.0032f;
                        if (needYawFallback) {
                            dYawRad -= static_cast<float>(dx) * kMouseRadPerPx;
                        }
                        if (needPitchFallback) {
                            dPitchRad -= static_cast<float>(dy) * kMouseRadPerPx;
                        }
                    }
                }
            }
            lastCursor_ = pt;
            haveCursor_ = true;
        }

        // ---- 2. Keyboard inputs (via win32u!NtUserGetAsyncKeyState so ViceHook user32 hook never zeroes them) ----
        float fwdInput  = 0.0f;
        float sideInput = 0.0f;
        float upInput   = 0.0f;
        float speedMult = 1.0f;

        if (allowMoveInput) {
            if (keyDown('W')) fwdInput  += 1.0f;
            if (keyDown('S')) fwdInput  -= 1.0f;
            if (keyDown('D')) sideInput += 1.0f;
            if (keyDown('A')) sideInput -= 1.0f;
            if ((allowQE && keyDown('E')) || (allowArrowLook && keyDown(VK_SPACE))) upInput += 1.0f;
            if ((allowQE && keyDown('Q')) || keyDown(VK_CONTROL))                   upInput -= 1.0f;

            // Arrow keys as smooth look supplement (gated by allowArrowLook so menu navigation works)
            if (allowArrowLook) {
                const float arrowTurn = 1.55f * dt;  // rad/s
                if (keyDown(VK_LEFT))  dYawRad   += arrowTurn;
                if (keyDown(VK_RIGHT)) dYawRad   -= arrowTurn;
                if (keyDown(VK_UP))    dPitchRad += arrowTurn;
                if (keyDown(VK_DOWN))  dPitchRad -= arrowTurn;
            }

            // Z / X FOV zoom controls
            if (keyDown('Z')) adjustFov(-35.0f * dt);
            if (keyDown('X')) adjustFov(+35.0f * dt);

            if (keyDown(VK_SHIFT)) speedMult *= 3.0f;
            if (keyDown(VK_MENU))  speedMult *= 0.25f;
        }

        // ---- 3. Integrate camera position & orientation ----
        if (orbit_) {
            const float angSpeed = (0.65f + 0.14f * speed_) * speedMult;
            const float radSpeed = speed_ * 0.65f * speedMult;

            // A/D orbit azimuth, W/S zoom radius, Q/E elevation + mouse look
            orbitAzimuthTgt_ = wrapPi(orbitAzimuthTgt_ - sideInput * angSpeed * dt + dYawRad);
            orbitElevTgt_    = std::clamp(orbitElevTgt_ + upInput * angSpeed * 0.75f * dt - dPitchRad,
                                          -kMaxOrbitElev, kMaxOrbitElev);
            orbitRadiusTgt_  = std::clamp(orbitRadiusTgt_ - fwdInput * radSpeed * dt,
                                          kMinRadius, kMaxRadius);

            const float smooth = 1.0f - std::exp(-dt * 14.0f);
            updateOrbitPose(sceneCenter, smooth);
        } else {
            yawRad_   = wrapPi(yawRad_ + dYawRad);
            pitchRad_ = wrapPi(pitchRad_ + dPitchRad);

            const float moveStep = speed_ * speedMult * dt;
            const float cp = std::cos(pitchRad_);
            const float sp = std::sin(pitchRad_);
            const float cy = std::cos(yawRad_);
            const float sy = std::sin(yawRad_);

            const Vector3 fwd{-sy * cp, cy * cp, sp};
            const Vector3 right{cy, sy, 0.0f};

            camPos_.x += (fwd.x * fwdInput + right.x * sideInput) * moveStep;
            camPos_.y += (fwd.y * fwdInput + right.y * sideInput) * moveStep;
            camPos_.z += (fwd.z * fwdInput + upInput) * moveStep;
        }

        // ---- 4. Push transform to GTA VI script camera & streaming focus ----
        applyCamTransform();
        nat::setFocusPosAndVel(camPos_, Vector3{0.0f, 0.0f, 0.0f});

        // ---- 5. Verify candidate camera actually renders; fall back to next hash if not ----
        if (!verified_ && GetTickCount64() >= verifyAtTick_) {
            const Vector3 renderedPos = nat::getFinalRenderedCamCoord();
            const bool renders = nat::isCamRendering(cam_) || (dist3(renderedPos, camPos_) < 2.0f);
            if (renders) {
                verified_ = true;
            } else {
                destroyScriptCam();
                if (!tryNextCandidate()) {
                    disable();
                    return;
                }
            }
        }
    }

    void toggleOrbit() {
        setOrbit(!orbit_);
    }

    void setOrbit(bool enableOrbit) {
        if (orbit_ == enableOrbit) return;
        orbit_ = enableOrbit;
        ++initSerial_;
        if (orbit_) {
            // Re-sync spherical coordinates seamlessly from current camPos_ and last sceneCenter_
            const Vector3 pivot{lastCenter_.x, lastCenter_.y, lastCenter_.z + orbitPivotZ_};
            const float dx    = camPos_.x - pivot.x;
            const float dy    = camPos_.y - pivot.y;
            const float dz    = camPos_.z - pivot.z;
            const float r     = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float horiz = std::sqrt(dx * dx + dy * dy);
            orbitRadius_      = std::clamp(r, kMinRadius, kMaxRadius);
            orbitRadiusTgt_   = orbitRadius_;
            orbitElevation_   = std::clamp(std::atan2(dz, std::max(horiz, 0.01f)), -kMaxOrbitElev, kMaxOrbitElev);
            orbitElevTgt_     = orbitElevation_;
            orbitAzimuth_     = std::atan2(-dx, dy);
            orbitAzimuthTgt_  = orbitAzimuth_;
        }
    }

    void setLookAt(Vector3 pos, Vector3 target, float fovDeg) {
        orbit_    = false;
        camPos_   = pos;
        const Vector3 d = normalize3(Vector3{target.x - pos.x, target.y - pos.y, target.z - pos.z});
        pitchRad_ = std::asin(std::clamp(d.z, -0.999f, 0.999f));
        yawRad_   = std::atan2(-d.x, d.y);
        fov_      = std::clamp(fovDeg, kMinFov, kMaxFov);
        if (active_) {
            applyCamTransform();
            nat::setFocusPosAndVel(camPos_, Vector3{0.0f, 0.0f, 0.0f});
        }
    }

    void adjustFov(float delta) {
        fov_ = std::clamp(fov_ + delta, kMinFov, kMaxFov);
    }

    void setFov(float fovDeg) {
        fov_ = std::clamp(fovDeg, kMinFov, kMaxFov);
    }

    float getFov() const { return fov_; }

    void adjustSpeed(float mult) {
        if (mult > 0.0f && std::isfinite(mult)) {
            speed_ = std::clamp(speed_ * mult, kMinSpeed, kMaxSpeed);
        }
    }

    void setSpeed(float speedMps) {
        speed_ = std::clamp(speedMps, kMinSpeed, kMaxSpeed);
    }

    float getSpeed() const { return speed_; }

    // Camera Roll (Dutch Angle): -45° .. +45°
    static constexpr float kMaxRollDeg = 45.0f;
    void setRollDeg(float deg) {
        if (!std::isfinite(deg)) deg = 0.0f;
        rollRad_ = std::clamp(deg, -kMaxRollDeg, kMaxRollDeg) * kDeg2Rad;
    }
    void adjustRollDeg(float deltaDeg) {
        if (!std::isfinite(deltaDeg)) return;
        setRollDeg(getRollDeg() + deltaDeg);
    }
    void resetRoll() { rollRad_ = 0.0f; }
    float getRollRad() const { return rollRad_; }
    float getRollDeg() const { return rollRad_ * kRad2Deg; }

    bool     isActive() const       { return active_; }
    bool     isOrbit() const        { return orbit_; }
    Cam      camHandle() const      { return cam_; }
    uint32_t initSerial() const     { return initSerial_; }
    Vector3  getCamPos() const      { return camPos_; }
    float    getCamYawRad() const   { return yawRad_; }
    float    getCamPitchRad() const { return pitchRad_; }
    float    orbitAzimuth() const   { return orbitAzimuth_; }
    float    orbitElevation() const { return orbitElevation_; }
    float    orbitRadius() const    { return orbitRadius_; }
    float    orbitPivotZ() const    { return orbitPivotZ_; }

    void syncFromPerFrameHook(Vector3 pos, float yawRad, float pitchRad, float fovDeg, float rollRad = 0.0f) {
        camPos_   = pos;
        yawRad_   = yawRad;
        pitchRad_ = pitchRad;
        fov_      = std::clamp(fovDeg, kMinFov, kMaxFov);
        if (std::isfinite(rollRad)) {
            rollRad_ = std::clamp(rollRad, -kMaxRollDeg * kDeg2Rad, kMaxRollDeg * kDeg2Rad);
        }
    }

private:
    // Resolve win32u!NtUserGetAsyncKeyState so ViceHook's MinHook detour on user32!GetAsyncKeyState
    // never zeroes FreeCam movement keys (falls back to GetAsyncKeyState if unavailable).
    static bool keyDown(int vk) {
        using NtKeyFn = SHORT(WINAPI*)(int);
        static NtKeyFn s_ntKey = []() -> NtKeyFn {
            HMODULE w32u = GetModuleHandleW(L"win32u.dll");
            if (!w32u) w32u = LoadLibraryW(L"win32u.dll");
            return w32u ? reinterpret_cast<NtKeyFn>(GetProcAddress(w32u, "NtUserGetAsyncKeyState")) : nullptr;
        }();
        const SHORT state = s_ntKey ? s_ntKey(vk) : GetAsyncKeyState(vk);
        return (state & 0x8000) != 0;
    }

    static float dot3(Vector3 a, Vector3 b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    static float dist3(Vector3 a, Vector3 b) {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        const float dz = a.z - b.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    static Vector3 normalize3(Vector3 v) {
        const float len = std::sqrt(dot3(v, v));
        if (len > 1e-5f) return Vector3{v.x / len, v.y / len, v.z / len};
        return Vector3{0.0f, 1.0f, 0.0f};
    }

    static Vector3 dirFromRot(Vector3 rot, bool degrees) {
        const float k  = degrees ? kDeg2Rad : 1.0f;
        const float px = rot.x * k;
        const float yz = rot.z * k;
        return Vector3{-std::sin(yz) * std::cos(px), std::cos(yz) * std::cos(px), std::sin(px)};
    }

    static float wrap180(float deg) {
        while (deg >  180.0f) deg -= 360.0f;
        while (deg < -180.0f) deg += 360.0f;
        return deg;
    }

    static float wrapPi(float rad) {
        while (rad >  kPi) rad -= 2.0f * kPi;
        while (rad < -kPi) rad += 2.0f * kPi;
        return rad;
    }

    float toGameAngle(float rad) const {
        return rotIsDegrees() ? (rad * kRad2Deg) : rad;
    }

    float toDeg(float gameAngle) const {
        return rotIsDegrees() ? gameAngle : (gameAngle * kRad2Deg);
    }

    void updateOrbitPose(Vector3 sceneCenter, float smoothAlpha) {
        lastCenter_ = sceneCenter;

        const float dAz = wrapPi(orbitAzimuthTgt_ - orbitAzimuth_);
        orbitAzimuth_   = wrapPi(orbitAzimuth_ + dAz * smoothAlpha);
        orbitElevation_ += (orbitElevTgt_ - orbitElevation_) * smoothAlpha;
        orbitRadius_    += (orbitRadiusTgt_ - orbitRadius_) * smoothAlpha;

        const Vector3 pivot{sceneCenter.x, sceneCenter.y, sceneCenter.z + orbitPivotZ_};
        const float ce = std::cos(orbitElevation_);
        const float se = std::sin(orbitElevation_);
        const float sa = std::sin(orbitAzimuth_);
        const float ca = std::cos(orbitAzimuth_);

        // Camera position on sphere around pivot
        camPos_.x = pivot.x - sa * ce * orbitRadius_;
        camPos_.y = pivot.y + ca * ce * orbitRadius_;
        camPos_.z = pivot.z + se * orbitRadius_;

        // Point directly at pivot (analytical — stays exact all the way to ±89.8° without pole snap)
        yawRad_   = wrapPi(orbitAzimuth_ + kPi);
        pitchRad_ = -orbitElevation_;
    }

    void applyCamTransform() {
        if (cam_ < 0) return;
        nat::setCamCoord(cam_, camPos_, false);
        nat::setCamRot(cam_, Vector3{toGameAngle(pitchRad_), toGameAngle(rollRad_), toGameAngle(yawRad_)}, 2, false);
        nat::setCamFov(cam_, fov_);
    }

    bool tryNextCandidate() {
        while (candidateIdx_ < 2) {
            const Hash h  = candidates_[candidateIdx_++];
            const Cam c   = nat::createCamera(h, false);
            if (c < 0) continue;
            cam_ = c;
            nat::setCamActive(cam_, true);
            applyCamTransform();
            nat::renderScriptCams(true, false, 0, true, false, 0);
            verifyAtTick_ = GetTickCount64() + 350ULL;
            verified_     = false;
            return true;
        }
        return false;
    }

    void destroyScriptCam() {
        if (cam_ >= 0) {
            if (nat::doesCamExist(cam_)) {
                nat::setCamActive(cam_, false);
                nat::destroyCam(cam_, false);
            }
            cam_ = -1;
        }
        nat::renderScriptCams(false, false, 0, true, false, 0);
    }

    // Rotation unit learner state (0=unknown/assume rad on GTA VI, 1=deg, 2=rad)
    int rotUnits_ = 0;
    int degVotes_ = 0;
    int radVotes_ = 0;

    // Script camera state
    bool      active_        = false;
    bool      orbit_         = true;
    bool      verified_      = false;
    uint32_t  initSerial_    = 0;
    Cam       cam_           = -1;
    Hash      candidates_[2] = {};
    int       candidateIdx_  = 0;
    ULONGLONG verifyAtTick_  = 0;

    // Camera transform & tuning
    Vector3 camPos_{};
    Vector3 lastCenter_{};
    float   yawRad_   = 0.0f;
    float   pitchRad_ = 0.0f;
    float   rollRad_  = 0.0f;
    float   speed_    = 3.0f;
    float   fov_      = 55.0f;

    // Orbit spherical parameters
    float orbitPivotZ_     = 0.85f;
    float orbitRadius_     = 2.35f;
    float orbitRadiusTgt_  = 2.35f;
    float orbitAzimuth_    = 0.0f;
    float orbitAzimuthTgt_ = 0.0f;
    float orbitElevation_  = 0.14f;
    float orbitElevTgt_    = 0.14f;

    // Mouse look tracking
    Vector3 lastGpRot_{};
    bool    haveGpRot_      = false;
    POINT   lastCursor_{};
    bool    haveCursor_          = false;
    int     gpStaticFrames_      = 0;
    int     gpPitchStaticFrames_ = 0;
};

// ============================================================================
//  SceneZoomCam — Smooth Mouse-Wheel Zoom for Normal (Non-FreeCam) Scene Mode
//
//  Activates lazily on the first mouse-wheel scroll during an active OStim
//  scene (while FreeCam is OFF). Keeps normal mouse-look / right-stick orbit
//  intact by following GET_GAMEPLAY_CAM_ROT deltas (with GetCursorPos fallback),
//  and smoothly zooms camera distance between kMinDist (0.45m) and kMaxDist (6.0m).
// ============================================================================
class SceneZoomCam {
public:
    static constexpr float kPi      = FreeCam::kPi;
    static constexpr float kDeg2Rad = FreeCam::kDeg2Rad;
    static constexpr float kRad2Deg = FreeCam::kRad2Deg;
    static constexpr float kMinDist     = 0.45f;
    static constexpr float kMaxDist     = 6.0f;
    static constexpr float kPivotZ      = 0.85f;
    static constexpr float kMaxPitchRad = 89.8f * kDeg2Rad;

    bool isActive() const { return active_; }
    float distance() const { return dist_; }

    void onWheelDelta(int wheelDelta, const Vector3& sceneCenter, bool rotIsDegrees) {
        if (wheelDelta == 0) return;
        const float notches = std::clamp(static_cast<float>(wheelDelta) / 120.0f, -6.0f, 6.0f);

        if (!active_) {
            if (!activate(sceneCenter, rotIsDegrees)) {
                return;
            }
        }
        // Wheel up (notches > 0) zooms in; wheel down (notches < 0) zooms out.
        distTgt_ = std::clamp(distTgt_ * std::pow(0.86f, notches), kMinDist, kMaxDist);
    }

    void disable() {
        destroyScriptCam();
        active_              = false;
        verified_            = false;
        haveGpRot_           = false;
        haveCursor_          = false;
        gpStaticFrames_      = 0;
        gpPitchStaticFrames_ = 0;
        blendAlpha_          = 1.0f;
    }

    void tick(float dtSec, const Vector3& sceneCenter, bool rotIsDegrees, bool allowLookInput) {
        if (!active_) return;
        const float dt = std::clamp(dtSec, 0.0005f, 0.10f);

        // ---- 1. Mouse / right-stick look (primary: gameplay cam rot deltas; fallback: GetCursorPos) ----
        float dYawRad   = 0.0f;
        float dPitchRad = 0.0f;

        const Vector3 gpRot = nat::getGameplayCamRot(2);
        bool gpYawMoved   = false;
        bool gpPitchMoved = false;
        if (haveGpRot_ && std::isfinite(gpRot.x + gpRot.z)) {
            const float rawDYaw   = wrap180(toDeg(gpRot.z, rotIsDegrees) - toDeg(lastGpRot_.z, rotIsDegrees));
            const float rawDPitch = toDeg(gpRot.x, rotIsDegrees) - toDeg(lastGpRot_.x, rotIsDegrees);
            if (std::fabs(rawDYaw) > 1e-4f) {
                gpYawMoved      = true;
                gpStaticFrames_ = 0;
                if (allowLookInput) {
                    dYawRad += rawDYaw * kDeg2Rad;
                }
            } else if (gpStaticFrames_ < 100) {
                ++gpStaticFrames_;
            }
            if (std::fabs(rawDPitch) > 1e-4f) {
                gpPitchMoved         = true;
                gpPitchStaticFrames_ = 0;
                if (allowLookInput) {
                    dPitchRad += rawDPitch * kDeg2Rad;
                }
            } else if (gpPitchStaticFrames_ < 100) {
                ++gpPitchStaticFrames_;
            }
        }
        lastGpRot_ = gpRot;
        haveGpRot_ = true;

        // Raw mouse motion (Raw Input hook): works past the gameplay camera's pitch limit and with a centred cursor.
        int rawDx = 0, rawDy = 0;
        hooks::kb_filter::consumeRawMouse(rawDx, rawDy);
        const ULONGLONG rawAt  = hooks::kb_filter::g_lastRawMoveMs.load(std::memory_order_relaxed);
        const bool      rawLive = rawAt != 0 && GetTickCount64() - rawAt < 2000ULL;

        POINT pt{};
        if (GetCursorPos(&pt)) {
            const bool needYawFallback   = !gpYawMoved && gpStaticFrames_ >= 6;
            const bool needPitchFallback = !gpPitchMoved && gpPitchStaticFrames_ >= 2;
            if (rawLive && allowLookInput) {
                constexpr float kRawRadPerCount = 0.0032f;
                if (needYawFallback && std::abs(rawDx) < 2000) dYawRad -= static_cast<float>(rawDx) * kRawRadPerCount;
                if (needPitchFallback && std::abs(rawDy) < 2000) dPitchRad -= static_cast<float>(rawDy) * kRawRadPerCount;
            } else if (haveCursor_ && (needYawFallback || needPitchFallback) && allowLookInput) {
                const int dx = pt.x - lastCursor_.x;
                const int dy = pt.y - lastCursor_.y;
                if ((dx != 0 || dy != 0) && std::abs(dx) < 350 && std::abs(dy) < 350) {
                    HWND fg = GetForegroundWindow();
                    DWORD fgPid = 0;
                    const bool focused = (fg != nullptr &&
                                          GetWindowThreadProcessId(fg, &fgPid) != 0 &&
                                          fgPid == GetCurrentProcessId());
                    if (focused) {
                        constexpr float kMouseRadPerPx = 0.0032f;
                        if (needYawFallback) {
                            dYawRad -= static_cast<float>(dx) * kMouseRadPerPx;
                        }
                        if (needPitchFallback) {
                            dPitchRad -= static_cast<float>(dy) * kMouseRadPerPx;
                        }
                    }
                }
            }
            lastCursor_ = pt;
            haveCursor_ = true;
        }

        yawRad_   = wrapPi(yawRad_ + dYawRad);
        pitchRad_ = std::clamp(pitchRad_ + dPitchRad, -kMaxPitchRad, kMaxPitchRad);

        // ---- 2. Smooth distance zoom & orbit position around scene pivot ----
        const float smooth = 1.0f - std::exp(-dt * 14.0f);
        dist_ += (distTgt_ - dist_) * smooth;

        const float cp = std::cos(pitchRad_);
        const float sp = std::sin(pitchRad_);
        const float cy = std::cos(yawRad_);
        const float sy = std::sin(yawRad_);
        const Vector3 fwd{-sy * cp, cy * cp, sp};

        const Vector3 pivot{sceneCenter.x, sceneCenter.y, sceneCenter.z + kPivotZ};
        const Vector3 desiredPos{
            pivot.x - fwd.x * dist_,
            pivot.y - fwd.y * dist_,
            pivot.z - fwd.z * dist_,
        };

        if (blendAlpha_ < 1.0f) {
            blendAlpha_ = std::min(1.0f, blendAlpha_ + dt * 6.5f);
            const float t = blendAlpha_ * blendAlpha_ * (3.0f - 2.0f * blendAlpha_);
            camPos_.x = startPos_.x + (desiredPos.x - startPos_.x) * t;
            camPos_.y = startPos_.y + (desiredPos.y - startPos_.y) * t;
            camPos_.z = startPos_.z + (desiredPos.z - startPos_.z) * t;
        } else {
            camPos_ = desiredPos;
        }

        applyCamTransform(rotIsDegrees);

        // ---- 3. Verify candidate camera renders; fall back if needed ----
        if (!verified_ && GetTickCount64() >= verifyAtTick_) {
            const Vector3 renderedPos = nat::getFinalRenderedCamCoord();
            const bool renders = nat::isCamRendering(cam_) || (dist3(renderedPos, camPos_) < 2.0f);
            if (renders) {
                verified_ = true;
            } else {
                destroyScriptCam();
                if (!tryNextCandidate(rotIsDegrees)) {
                    disable();
                    return;
                }
            }
        }
    }

private:
    static float dist3(Vector3 a, Vector3 b) {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        const float dz = a.z - b.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    static float wrap180(float deg) {
        while (deg >  180.0f) deg -= 360.0f;
        while (deg < -180.0f) deg += 360.0f;
        return deg;
    }

    static float wrapPi(float rad) {
        while (rad >  kPi) rad -= 2.0f * kPi;
        while (rad < -kPi) rad += 2.0f * kPi;
        return rad;
    }

    static float toDeg(float gameAngle, bool rotIsDegrees) {
        return rotIsDegrees ? gameAngle : (gameAngle * kRad2Deg);
    }

    static float toRad(float gameAngle, bool rotIsDegrees) {
        return rotIsDegrees ? (gameAngle * kDeg2Rad) : gameAngle;
    }

    static float toGameAngle(float rad, bool rotIsDegrees) {
        return rotIsDegrees ? (rad * kRad2Deg) : rad;
    }

    bool activate(const Vector3& sceneCenter, bool rotIsDegrees) {
        const Vector3 gpPos = nat::getGameplayCamCoord();
        const Vector3 gpRot = nat::getGameplayCamRot(2);
        const float   gpFov = nat::getGameplayCamFov();

        if (!std::isfinite(gpPos.x + gpPos.y + gpPos.z + gpRot.x + gpRot.z)) {
            return false;
        }

        const Vector3 pivot{sceneCenter.x, sceneCenter.y, sceneCenter.z + kPivotZ};
        dist_    = std::clamp(dist3(gpPos, pivot), kMinDist, kMaxDist);
        distTgt_ = dist_;
        fov_     = (std::isfinite(gpFov) && gpFov >= 25.0f && gpFov <= 100.0f) ? gpFov : 52.0f;

        yawRad_     = wrapPi(toRad(gpRot.z, rotIsDegrees));
        pitchRad_   = std::clamp(toRad(gpRot.x, rotIsDegrees), -kMaxPitchRad, kMaxPitchRad);
        startPos_   = gpPos;
        camPos_     = gpPos;
        blendAlpha_ = 0.0f;

        lastGpRot_           = gpRot;
        haveGpRot_           = true;
        haveCursor_          = false;
        gpStaticFrames_      = 0;
        gpPitchStaticFrames_ = 0;

        candidates_[0] = joaat("DEFAULT_SCRIPTED_CAMERA");
        candidates_[1] = joaat("DEFAULT_SCRIPTED_FLY_CAMERA");
        candidateIdx_  = 0;
        verified_      = false;

        if (!tryNextCandidate(rotIsDegrees)) {
            disable();
            return false;
        }
        active_ = true;
        return true;
    }

    void applyCamTransform(bool rotIsDegrees) {
        if (cam_ < 0) return;
        nat::setCamCoord(cam_, camPos_, false);
        nat::setCamRot(cam_, Vector3{toGameAngle(pitchRad_, rotIsDegrees), 0.0f, toGameAngle(yawRad_, rotIsDegrees)}, 2, false);
        nat::setCamFov(cam_, fov_);
    }

    bool tryNextCandidate(bool rotIsDegrees) {
        while (candidateIdx_ < 2) {
            const Hash h = candidates_[candidateIdx_++];
            const Cam  c = nat::createCamera(h, false);
            if (c < 0) continue;
            cam_ = c;
            nat::setCamActive(cam_, true);
            applyCamTransform(rotIsDegrees);
            nat::renderScriptCams(true, false, 0, true, false, 0);
            verifyAtTick_ = GetTickCount64() + 350ULL;
            verified_     = false;
            return true;
        }
        return false;
    }

    void destroyScriptCam() {
        if (cam_ >= 0) {
            if (nat::doesCamExist(cam_)) {
                nat::setCamActive(cam_, false);
                nat::destroyCam(cam_, false);
            }
            cam_ = -1;
        }
        nat::renderScriptCams(false, false, 0, true, false, 0);
    }

    bool      active_        = false;
    bool      verified_      = false;
    Cam       cam_           = -1;
    Hash      candidates_[2] = {};
    int       candidateIdx_  = 0;
    ULONGLONG verifyAtTick_  = 0;

    Vector3   startPos_{};
    Vector3   camPos_{};
    float     blendAlpha_    = 1.0f;
    float     yawRad_        = 0.0f;
    float     pitchRad_      = 0.0f;
    float     dist_          = 2.35f;
    float     distTgt_       = 2.35f;
    float     fov_           = 52.0f;

    Vector3   lastGpRot_{};
    bool      haveGpRot_      = false;
    POINT     lastCursor_{};
    bool      haveCursor_          = false;
    int       gpStaticFrames_      = 0;
    int       gpPitchStaticFrames_ = 0;
};

}  // namespace ostim
