// tests/test_block1.cpp — Standalone C++20 unit tests for Block 1 subsystems:
//   - VSU (Various States of Undress) staged & bottom-only state machine (vsu_undress.h)
//   - OCum Ascended context classification, spurt pulse sync, multi-layer stacking & drying (physiology_engine.h)
//   - OSweat & OBlush continuous buildup, climax peak, afterglow linger & post-scene decay (physiology_engine.h)
//   - OInflation (Cumflation) ease-in, hold, multi-climax stacking cap, deflation & belly morph deltas (physiology_engine.h)
//
// Compile & run:
//   g++ -std=c++20 -O2 -Wall -Wextra -DOSTIM_PHYS_PURE_ONLY -IOStimGTA/src OStimGTA/tests/test_block1.cpp -o /tmp/test_block1 && /tmp/test_block1

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "vsu_undress.h"
#include "physiology_engine.h"

namespace {

int g_failed = 0;
int g_passed = 0;

#define EXPECT_TRUE(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond);             \
            ++g_failed;                                                                        \
        } else {                                                                               \
            ++g_passed;                                                                        \
        }                                                                                      \
    } while (0)

#define EXPECT_EQ(a, b)                                                                        \
    do {                                                                                       \
        const auto _va = (a);                                                                  \
        const auto _vb = (b);                                                                  \
        if (!(_va == _vb)) {                                                                   \
            std::fprintf(stderr, "FAIL [%s:%d]: %s == %s\n", __FILE__, __LINE__, #a, #b);      \
            ++g_failed;                                                                        \
        } else {                                                                               \
            ++g_passed;                                                                        \
        }                                                                                      \
    } while (0)

#define EXPECT_NEAR(a, b, eps)                                                                 \
    do {                                                                                       \
        const double _va = static_cast<double>(a);                                             \
        const double _vb = static_cast<double>(b);                                             \
        if (std::fabs(_va - _vb) > static_cast<double>(eps)) {                                 \
            std::fprintf(stderr, "FAIL [%s:%d]: |%s (%f) - %s (%f)| > %f\n",                   \
                         __FILE__, __LINE__, #a, _va, #b, _vb, static_cast<double>(eps));      \
            ++g_failed;                                                                        \
        } else {                                                                               \
            ++g_passed;                                                                        \
        }                                                                                      \
    } while (0)

void testVsuStageFlags() {
    using namespace ostim::vsu;

    // Dressed -> nothing stripped
    const StageCategoryFlags f0 = computeStageFlags(UndressStage::Dressed, false);
    EXPECT_TRUE(!f0.stripHeadgear && !f0.stripOuterUpper && !f0.stripMidUpper &&
                !f0.stripUnderUpper && !f0.stripUnderLower && !f0.equipUpperAnatomy && !f0.equipLowerAnatomy);

    // Staged 1 (Outerwear): headgear, hands, body gear, outer upper only
    const StageCategoryFlags f1 = computeStageFlags(UndressStage::Outerwear, false);
    EXPECT_TRUE(f1.stripHeadgear && f1.stripHands && f1.stripBodyGear && f1.stripOuterUpper);
    EXPECT_TRUE(!f1.stripMidUpper && !f1.stripMidLower && !f1.stripFeet);
    EXPECT_TRUE(!f1.stripUnderUpper && !f1.stripUnderLower && !f1.equipUpperAnatomy && !f1.equipLowerAnatomy);

    // Staged 2 (Underwear): adds mid upper/lower + feet, preserves bra & panties
    const StageCategoryFlags f2 = computeStageFlags(UndressStage::Underwear, false);
    EXPECT_TRUE(f2.stripOuterUpper && f2.stripMidUpper && f2.stripMidLower && f2.stripFeet);
    EXPECT_TRUE(!f2.stripUnderUpper && !f2.stripUnderLower && !f2.equipUpperAnatomy && !f2.equipLowerAnatomy);

    // Staged 3 (Nude): strips underwear & equips both anatomies
    const StageCategoryFlags f3 = computeStageFlags(UndressStage::Nude, false);
    EXPECT_TRUE(f3.stripUnderUpper && f3.stripUnderLower && f3.equipUpperAnatomy && f3.equipLowerAnatomy);

    // BottomOnly (Quickie): NEVER strips headgear, hands, upper garments, feet, or upper anatomy
    const StageCategoryFlags b2 = computeStageFlags(UndressStage::Underwear, true);
    EXPECT_TRUE(b2.stripBodyGear && b2.stripMidLower);
    EXPECT_TRUE(!b2.stripHeadgear && !b2.stripHands && !b2.stripOuterUpper &&
                !b2.stripMidUpper && !b2.stripUnderUpper && !b2.stripFeet && !b2.equipUpperAnatomy);
    EXPECT_TRUE(!b2.stripUnderLower && !b2.equipLowerAnatomy);

    const StageCategoryFlags b3 = computeStageFlags(UndressStage::Nude, true);
    EXPECT_TRUE(b3.stripBodyGear && b3.stripMidLower && b3.stripUnderLower && b3.equipLowerAnatomy);
    EXPECT_TRUE(!b3.stripOuterUpper && !b3.stripMidUpper && !b3.stripUnderUpper && !b3.equipUpperAnatomy);

    // Mode clamping & equivalent Skyrim slot masks
    EXPECT_EQ(clampVsuMode(-5), VsuMode::Off);
    EXPECT_EQ(clampVsuMode(1),  VsuMode::Staged);
    EXPECT_EQ(clampVsuMode(2),  VsuMode::BottomOnly);
    EXPECT_EQ(clampVsuMode(99), VsuMode::BottomOnly);
    EXPECT_EQ(stageToEquivalentMask(UndressStage::Underwear, true), 0u);
    EXPECT_TRUE(stageToEquivalentMask(UndressStage::Nude, true) != 0u);
    EXPECT_TRUE(stageToEquivalentMask(UndressStage::Nude, false) >
                stageToEquivalentMask(UndressStage::Nude, true));
}

void testVsuProgressionAndController() {
    using namespace ostim::vsu;

    // Idle low-arousal stays Dressed
    VsuSceneSignals sig{};
    sig.autoUndress = true;
    sig.isIdlePose  = true;
    sig.excitement  = 0.0f;
    EXPECT_EQ(computeDesiredStage(VsuMode::Staged, sig), UndressStage::Dressed);

    // Kissing -> Outerwear (Stage 1)
    sig.isIdlePose = false;
    sig.isKissing  = true;
    EXPECT_EQ(computeDesiredStage(VsuMode::Staged, sig), UndressStage::Outerwear);

    // Foreplay -> Underwear (Stage 2)
    sig.isForeplay = true;
    EXPECT_EQ(computeDesiredStage(VsuMode::Staged, sig), UndressStage::Underwear);

    // Monotonicity: returning to Idle must NOT regress stage
    sig.currentStage = static_cast<uint8_t>(UndressStage::Underwear);
    sig.isForeplay   = false;
    sig.isKissing    = false;
    sig.isIdlePose   = true;
    EXPECT_EQ(computeDesiredStage(VsuMode::Staged, sig), UndressStage::Underwear);

    // Oral / Sexual action -> Nude (Stage 3)
    sig.isIdlePose     = false;
    sig.isSexualAction = true;
    EXPECT_EQ(computeDesiredStage(VsuMode::Staged, sig), UndressStage::Nude);

    // noStrip and VsuMode::Off must freeze stage
    sig.noStrip = true;
    EXPECT_EQ(computeDesiredStage(VsuMode::Staged, sig), UndressStage::Underwear);
    sig.noStrip = false;
    EXPECT_EQ(computeDesiredStage(VsuMode::Off, sig), UndressStage::Underwear);

    // Controller cadence with enableUndressAnim = true steps 1 -> 2 -> 3 one layer at a time
    ActorVsuController ctrl{};
    const bool cue = ctrl.requestStage(UndressStage::Nude, /*enableUndressAnim=*/true, /*urgentImmediate=*/false);
    EXPECT_TRUE(cue);
    UndressStage out = UndressStage::Dressed;
    EXPECT_TRUE(!ctrl.tick(0.20f, true, out));  // still waiting 0.40s intro beat
    EXPECT_TRUE(ctrl.tick(0.25f, true, out));
    EXPECT_EQ(out, UndressStage::Outerwear);
    EXPECT_TRUE(!ctrl.tick(0.20f, true, out));  // 0.45s cadence between layers
    EXPECT_TRUE(ctrl.tick(0.30f, true, out));
    EXPECT_EQ(out, UndressStage::Underwear);
    EXPECT_TRUE(ctrl.tick(0.50f, true, out));
    EXPECT_EQ(out, UndressStage::Nude);
    EXPECT_TRUE(!ctrl.tick(1.0f, true, out));   // settled

    // Controller without anim jumps straight to Nude
    ctrl.reset();
    EXPECT_TRUE(!ctrl.requestStage(UndressStage::Nude, false, true));
    EXPECT_TRUE(ctrl.tick(0.0f, false, out));
    EXPECT_EQ(out, UndressStage::Nude);
}

void testOCumContextSpurtsAndLayers() {
    using namespace ostim::phys;

    // Solo -> Ground
    CumContextInput in{};
    in.hasPartner = false;
    EXPECT_EQ(classifyCumContext(in), CumContext::Ground);

    // Internal Vaginal
    in.hasPartner          = true;
    in.penisTargetMode     = 4;
    in.distToPartnerPelvis = 0.22f;
    EXPECT_EQ(classifyCumContext(in), CumContext::InternalVaginal);
    EXPECT_TRUE(isInternalCumContext(CumContext::InternalVaginal));

    // Internal Anal
    in.penisTargetMode = 5;
    EXPECT_EQ(classifyCumContext(in), CumContext::InternalAnal);
    EXPECT_TRUE(isInternalCumContext(CumContext::InternalAnal));

    // Pullout overrides internal penetration -> BackGlutes when back-tagged
    in.isPullout    = true;
    in.isBackTagged = true;
    EXPECT_EQ(classifyCumContext(in), CumContext::BackGlutes);
    EXPECT_TRUE(!isInternalCumContext(CumContext::BackGlutes));

    // Explicit facial & chest tags
    in = CumContextInput{};
    in.hasPartner     = true;
    in.isFacialTagged = true;
    EXPECT_EQ(classifyCumContext(in), CumContext::Facial);
    in.isFacialTagged = false;
    in.isChestTagged  = true;
    EXPECT_EQ(classifyCumContext(in), CumContext::ChestBelly);

    // Oral close vs pulled back
    in = CumContextInput{};
    in.hasPartner        = true;
    in.penisTargetMode   = 1;
    in.distToPartnerFace = 0.16f;
    EXPECT_EQ(classifyCumContext(in), CumContext::Oral);
    in.distToPartnerFace = 0.38f;
    EXPECT_EQ(classifyCumContext(in), CumContext::Facial);

    // Spurt pulse sync — external facial fires PTFX spurts, commits body decal once, never triggers inflation
    ClimaxSpurtTracker sp{};
    sp.start(CumContext::Facial, 1, 5.0f, 1.0f);
    int ptfxCount = 0;
    int decalCount = 0;
    int inflCount = 0;
    for (int step = 0; step < 260; ++step) {
        const auto o = sp.step(0.02f, 0.0f, /*hasLivePpaThrob=*/false, /*depth01=*/0.0f, 1.0f);
        if (o.firePtfx)         ++ptfxCount;
        if (o.applyBodyDecal)   ++decalCount;
        if (o.triggerInflation) ++inflCount;
    }
    EXPECT_TRUE(ptfxCount >= 4 && ptfxCount <= 7);
    EXPECT_EQ(decalCount, 1);
    EXPECT_EQ(inflCount, 0);

    // Spurt pulse sync — deeply internal vaginal suppresses early PTFX, triggers inflation once, commits decal once
    sp.start(CumContext::InternalVaginal, 1, 5.0f, 1.0f);
    ptfxCount = 0;
    decalCount = 0;
    inflCount = 0;
    for (int step = 0; step < 260; ++step) {
        const auto o = sp.step(0.02f, 0.0f, false, /*depth01=*/0.85f, 1.0f);
        if (o.firePtfx)         ++ptfxCount;
        if (o.applyBodyDecal)   ++decalCount;
        if (o.triggerInflation) ++inflCount;
    }
    EXPECT_TRUE(ptfxCount <= 2);  // only final subtle overflow drip
    EXPECT_EQ(decalCount, 1);
    EXPECT_EQ(inflCount, 1);

    // Multi-layer stacking (max 3) & smooth drying to 0
    PedCumState pcs{};
    pcs.addDeposit(CumZone::Face, 0.40f, 60.0f);
    pcs.addDeposit(CumZone::Face, 0.40f, 60.0f);
    pcs.addDeposit(CumZone::Face, 0.40f, 60.0f);
    pcs.addDeposit(CumZone::Face, 0.40f, 60.0f);
    EXPECT_EQ(pcs.zones[static_cast<size_t>(CumZone::Face)].layers, 3);
    EXPECT_NEAR(pcs.maxIntensity(), 1.0f, 1e-4);

    // After 20s (< 55% of 60s), still vivid
    EXPECT_TRUE(!pcs.tickDecay(20.0f));
    EXPECT_NEAR(pcs.maxIntensity(), 1.0f, 1e-4);

    // After another 25s (45s / 60s), fading
    EXPECT_TRUE(!pcs.tickDecay(25.0f));
    EXPECT_TRUE(pcs.maxIntensity() > 0.2f && pcs.maxIntensity() < 0.7f);

    // After another 20s (65s >= 60s), dried away cleanly
    EXPECT_TRUE(pcs.tickDecay(20.0f));
    EXPECT_TRUE(!pcs.hasAny());
    EXPECT_EQ(pcs.totalLayers(), 0);

    // Direction-to-Euler check (+Y forward -> pitch 0, yaw 0; +Z up -> pitch +90)
    float rot[3] = {};
    const float fwdY[3] = {0.0f, 1.0f, 0.0f};
    dirToEulerDeg(fwdY, rot);
    EXPECT_NEAR(rot[0], 0.0f, 1e-3);
    EXPECT_NEAR(rot[2], 0.0f, 1e-3);
    const float upZ[3] = {0.0f, 0.0f, 1.0f};
    dirToEulerDeg(upZ, rot);
    EXPECT_NEAR(rot[0], 90.0f, 1e-3);
}

void testOSweatAndOBlush() {
    using namespace ostim::phys;

    SweatBlushState st{};
    SweatBlushInput in{};
    in.inScene       = true;
    in.excitement01  = 0.85f;
    in.stamina01     = 0.40f;
    in.displaySpeed  = 1.8f;
    in.sweatEnabled  = true;
    in.sweatStrength = 1.0f;
    in.blushEnabled  = true;
    in.blushStrength = 1.0f;

    // 40 seconds of active scene builds sweat and blush smoothly
    for (int i = 0; i < 400; ++i) {
        stepSweatBlush(st, in, 0.1f);
    }
    EXPECT_TRUE(st.sweat01 > 0.55f && st.sweat01 <= 1.0f);
    EXPECT_TRUE(st.blush01 > 0.60f && st.blush01 <= 1.0f);
    EXPECT_TRUE(computeWetnessHeight(st.sweat01) > 0.0f);
    EXPECT_NEAR(computeWetnessHeight(0.05f), -1.0f, 1e-4);

    // Climax pushes blush & sweat near peak
    in.isClimaxing = true;
    for (int i = 0; i < 40; ++i) {
        stepSweatBlush(st, in, 0.1f);
    }
    EXPECT_TRUE(st.blush01 > 0.92f);
    EXPECT_TRUE(st.sweat01 > 0.80f);

    // Afterglow lingers warmly
    in.isClimaxing  = false;
    in.isAfterglow  = true;
    in.excitement01 = 0.15f;
    for (int i = 0; i < 50; ++i) {
        stepSweatBlush(st, in, 0.1f);
    }
    EXPECT_TRUE(st.blush01 > 0.62f);

    // Post-scene cools down back to 0 cleanly
    in.inScene     = false;
    in.isAfterglow = false;
    for (int i = 0; i < 5000; ++i) {
        stepSweatBlush(st, in, 0.1f);
    }
    EXPECT_NEAR(st.sweat01, 0.0f, 1e-4);
    EXPECT_NEAR(st.blush01, 0.0f, 1e-4);
}

void testOInflation() {
    using namespace ostim::phys;

    InflationState st{};
    triggerInflation(st, 1.0f, 100.0f);
    EXPECT_EQ(st.stackCount, 1);
    EXPECT_NEAR(st.targetAmount, 0.52f, 1e-3);

    // Ease-in over 6s reaches target cleanly
    for (int i = 0; i < 60; ++i) stepInflation(st, 0.1f);
    EXPECT_NEAR(st.currentAmount, 0.52f, 0.02);

    // Second internal climax stacks smoothly up to cap
    triggerInflation(st, 1.0f, 100.0f);
    EXPECT_EQ(st.stackCount, 2);
    for (int i = 0; i < 60; ++i) stepInflation(st, 0.1f);
    EXPECT_NEAR(st.currentAmount, 0.86f, 0.02);

    // Morph deltas stay within natural bounds (ch 10 belly_round > ch 8 belly_fat)
    const BellyMorphDeltas d = computeInflationMorphs(st.currentAmount);
    EXPECT_TRUE(d.bellyRoundDelta > 0.70f && d.bellyRoundDelta <= 1.65f);
    EXPECT_TRUE(d.bellyFatDelta > 0.20f && d.bellyFatDelta <= 0.65f);
    EXPECT_TRUE(d.bellyRoundDelta > d.bellyFatDelta);

    // Spamming 10 climaxes never exceeds cap (1.35 * str)
    for (int k = 0; k < 10; ++k) triggerInflation(st, 1.0f, 60.0f);
    EXPECT_TRUE(st.targetAmount <= 1.351f);

    // Deflation after hold returns cleanly to exact 0
    for (int i = 0; i < 2000; ++i) stepInflation(st, 0.1f);
    EXPECT_NEAR(st.currentAmount, 0.0f, 1e-5);
    EXPECT_NEAR(st.targetAmount, 0.0f, 1e-5);
    EXPECT_EQ(st.stackCount, 0);
}

}  // namespace

int main() {
    testVsuStageFlags();
    testVsuProgressionAndController();
    testOCumContextSpurtsAndLayers();
    testOSweatAndOBlush();
    testOInflation();

    std::printf("Block 1 unit tests: %d passed, %d failed\n", g_passed, g_failed);
    return (g_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
