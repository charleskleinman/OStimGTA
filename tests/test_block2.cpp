// tests/test_block2.cpp — Deterministic unit tests for Block 2:
//   - PhotoMode pure math (Roll clamping/stepping, DoF plane monotonicity & autofocus, ManualExprPreset mapping)
//   - SceneLighting pure math (AutoDarkness day/dusk/night/interior/shade curve, 3-point AutoLightRig geometry, palettes)
#define OSTIM_PHOTO_MATH_ONLY
#define OSTIM_LIGHT_MATH_ONLY

#include "photomode.h"
#include "scene_lighting.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace ostim;

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (cond) {                                                            \
            ++g_pass;                                                          \
        } else {                                                               \
            ++g_fail;                                                          \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, msg); \
        }                                                                      \
    } while (0)

static void testPhotoRollAndExpr() {
    using namespace photo_math;
    CHECK(std::fabs(clampRollDeg(0.0f)) < 1e-5f, "roll 0 stays 0");
    CHECK(std::fabs(clampRollDeg(90.0f) - kMaxRollDeg) < 1e-5f, "roll +90 clamps to +45");
    CHECK(std::fabs(clampRollDeg(-90.0f) + kMaxRollDeg) < 1e-5f, "roll -90 clamps to -45");
    CHECK(std::fabs(clampRollDeg(std::numeric_limits<float>::quiet_NaN())) < 1e-5f, "NaN roll -> 0");
    CHECK(std::fabs(stepRollDeg(42.0f, 5.0f) - 45.0f) < 1e-5f, "stepRollDeg clamps upper");

    CHECK(clampExprPreset(-1) == ManualExprPreset::Auto, "negative preset clamps to Auto");
    CHECK(clampExprPreset(999) == ManualExprPreset::Auto, "overflow preset clamps to Auto");

    const auto autoMap = mapManualExpr(ManualExprPreset::Auto, true);
    CHECK(!autoMap.isOverride, "Auto preset is not an override");

    const auto ahegao = mapManualExpr(ManualExprPreset::Ahegao, true);
    CHECK(ahegao.isOverride && ahegao.enableAhegao && ahegao.faceMoodId == 3, "Ahegao enables ahegao + climax mood");

    const auto openF = mapManualExpr(ManualExprPreset::OpenMouth, true);
    const auto openM = mapManualExpr(ManualExprPreset::OpenMouth, false);
    CHECK(openF.faceMoodId == 4 && openF.oralJawExtra > openM.oralJawExtra, "OpenMouth female vs male jaw");
    CHECK(openM.faceMoodId == 5 && openM.oralOpen > 0.5f, "OpenMouth male mood");
}

static void testPhotoDof() {
    using namespace photo_math;
    const Vec3 cam{0.0f, 0.0f, 1.5f};
    const Vec3 eye{0.0f, 2.0f, 1.5f};

    const DofComputed off = computeDofParams(cam, eye, true, false, true, 1.6f, 0.65f, 55.0f);
    CHECK(!off.active && std::fabs(off.focusDist - 2.0f) < 1e-4f, "DoF off still reports autofocus dist");

    const DofComputed on = computeDofParams(cam, eye, true, true, true, 1.6f, 0.70f, 55.0f);
    CHECK(on.active && on.shallowMode, "DoF on with 0.70 strength enables shallowMode");
    CHECK(on.nearOutOfFocus < on.nearInFocus, "nearOut < nearIn");
    CHECK(on.nearInFocus < on.focusDist && on.focusDist < on.farInFocus, "focusDist inside sharp band");
    CHECK(on.farInFocus < on.farOutOfFocus, "farIn < farOut");

    const DofComputed manual = computeDofParams(cam, eye, true, true, false, 4.5f, 0.30f, 55.0f);
    CHECK(manual.active && !manual.shallowMode && std::fabs(manual.focusDist - 4.5f) < 1e-4f, "Manual DoF uses manualDist");

    const DofComputed tele = computeDofParams(cam, eye, true, true, true, 1.6f, 0.70f, 25.0f);
    CHECK((tele.farInFocus - tele.nearInFocus) < (on.farInFocus - on.nearInFocus), "Telephoto narrows sharp zone");
}

static void testSceneLighting() {
    using namespace light_math;
    CHECK(computeAutoDarkness(12, 0, false, true) == 0.0f, "Outdoor midday darkness = 0");
    CHECK(computeAutoDarkness(23, 0, false, true) == 1.0f, "Outdoor midnight darkness = 1");
    CHECK(computeAutoDarkness(2, 30, false, true) == 1.0f, "Outdoor 02:30 darkness = 1");
    const float dusk = computeAutoDarkness(19, 30, false, true);
    CHECK(dusk > 0.2f && dusk < 0.8f, "Dusk 19:30 smooth transition");
    CHECK(computeAutoDarkness(12, 0, true, true) >= 0.78f, "Interior midday >= 0.78");
    CHECK(computeAutoDarkness(12, 0, false, false) >= 0.48f, "Covered outdoor midday >= 0.48");

    RigInput in{};
    in.focusEye         = {10.0f, 20.0f, 1.6f};
    in.focusFwd         = {0.0f, 1.0f, 0.0f};
    in.hasFocusFace     = true;
    in.sceneMidHip      = {10.0f, 20.0f, 0.9f};
    in.sceneCenter      = {10.0f, 20.0f, 0.0f};
    in.camPos           = {10.0f, 22.0f, 1.6f};
    in.camFwd           = {0.0f, -1.0f, 0.0f};
    in.hasCam           = true;
    in.preset           = LightColorPreset::ViceNeon;
    in.masterFactor     = 1.0f;
    in.intensity        = 1.5f;
    in.range            = 5.0f;
    in.rimStrength      = 0.8f;
    in.enableCrotchFill = true;

    const AutoLightRig rig = computeAutoLightRig(in);
    CHECK(rig.faceKey.enabled && rig.rimBack.enabled && rig.sceneFill.enabled, "All 3 rig lights enabled");
    CHECK(rig.faceKey.pos.y > in.focusEye.y, "Face key light placed in front of face");
    CHECK(rig.rimBack.pos.y < in.focusEye.y, "Rim light placed behind face");
    CHECK(rig.faceKey.color.r == 255 && rig.rimBack.color.b == 255, "ViceNeon palette applied");

    in.masterFactor = 0.0f;
    const AutoLightRig offRig = computeAutoLightRig(in);
    CHECK(!offRig.faceKey.enabled && !offRig.rimBack.enabled && !offRig.sceneFill.enabled, "Zero master disables rig");
}

int main() {
    testPhotoRollAndExpr();
    testPhotoDof();
    testSceneLighting();
    std::printf("test_block2: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
