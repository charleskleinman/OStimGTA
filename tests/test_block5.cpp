// tests/test_block5.cpp — Unit tests for Block 5: Living World, Gameplay & GTA VI Integration (#11–#17).
// Compile & run on Linux/PengVIn compat:
//   g++ -std=c++20 -O2 -DOSTIM_PENGVIN -IOStimGTA/pengvin/compat -IOStimGTA/pengvin/include
//       -IOStimGTA/sdk -IOStimGTA/src OStimGTA/tests/test_block5.cpp -o /tmp/test_block5 && /tmp/test_block5

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "main.h"

#ifdef OSTIM_PENGVIN
#include <filesystem>
static std::string soDir, hostDataDir;
extern "C" const char* pv_get_so_dir() { return soDir.c_str(); }
extern "C" const char* pv_get_data_dir() { return hostDataDir.c_str(); }
#endif

// Minimal ViceHook SDK stubs required by headers in standalone test binary
extern "C" {
void* getGameBase() { return nullptr; }
uint32_t getGameVersion() { return 0; }
void logLine(const char*) {}
void showNotification(const char*) {}
BOOL nativeExists(uint64_t) { return FALSE; }
void nativeInit(uint64_t) {}
void nativePush64(uint64_t) {}
uint64_t* nativeCall() { static uint64_t z[4]{}; return z; }
void scriptWait(DWORD) {}
void scriptRegister(HMODULE, void (*)()) {}
void scriptUnregister(HMODULE) {}
void keyboardHandlerRegister(void (*)(DWORD, WORD, BYTE, BOOL, BOOL, BOOL, BOOL)) {}
void keyboardHandlerUnregister(void (*)(DWORD, WORD, BYTE, BOOL, BOOL, BOOL, BOOL)) {}
void drawRect(float, float, float, float, uint32_t) {}
void drawText(const char*, float, float, float, uint32_t, int) {}
int  createTexture(const char*) { return -1; }
void drawImage(int, float, float, float, float, float) {}
BOOL spawnObject(uint64_t, Vector3, Object*) { return FALSE; }
}

#include "config.h"
#include "ostim_graph.h"
#include "ostim_furniture.h"
#include "multithread_manager.h"
#include "social_reactions.h"
#include "aftercare_engine.h"
#include "romance_economy.h"
#include "archive_tracker.h"
#include "equip_props.h"

using namespace ostim;

static int g_passed = 0;

#define CHECK(cond)                                                                                   \
    do {                                                                                              \
        if (!(cond)) {                                                                                \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> " << #cond << "\n";         \
            std::exit(1);                                                                             \
        }                                                                                             \
        ++g_passed;                                                                                   \
    } while (0)

// #17: Vehicle Furniture Zones + strutil::furnitureMatches + VehicleSuspensionDriver
static void testVehicleFurnitureAndRocking() {
    Entity veh{};
    veh.a = 0x12345678ULL;
    const Vector3 entPos{100.0f, 200.0f, 10.0f};
    const Vector3 lo{-1.0f, -2.3f, -0.75f};
    const Vector3 hi{ 1.0f,  2.3f,  0.85f};

    const auto spots = FurnitureScanner::computeVehicleSpots(veh, entPos, 0.0f, lo, hi, 2.4f);
    CHECK(spots.size() == 4);
    CHECK(spots[0].type == "car_hood"     && spots[0].isVehicle && spots[0].vehicleZone == 1);
    CHECK(spots[1].type == "car_trunk"    && spots[1].isVehicle && spots[1].vehicleZone == 2);
    CHECK(spots[2].type == "car_backseat" && spots[2].isVehicle && spots[2].vehicleZone == 3);
    CHECK(spots[3].type == "car_interior" && spots[3].isVehicle && spots[3].vehicleZone == 4);
    // Hood must be ahead of trunk along +Y when heading == 0
    CHECK(spots[0].pos.y > spots[1].pos.y + 2.0f);
    // Surface Z of hood/trunk must be above backseat Z
    CHECK(spots[0].surfaceZ > spots[2].surfaceZ);

    // strutil::furnitureMatches compatibility with Skyrim/OStim furniture archetypes
    CHECK(strutil::furnitureMatches("table", "car_hood"));
    CHECK(strutil::furnitureMatches("bench", "car_trunk"));
    CHECK(strutil::furnitureMatches("bed",   "car_backseat"));
    CHECK(strutil::furnitureMatches("chair", "car_interior"));
    CHECK(strutil::furnitureMatches("car_hood", "car_hood"));
    CHECK(strutil::furnitureMatches("wall", "car_hood"));
    CHECK(!strutil::furnitureMatches("wall", "car_backseat"));

    // Suspension rocking math: higher speed & climax produce stronger bounce/pitch, zero strength produces zero
    const auto zeroImp   = VehicleSuspensionDriver::computeRockingImpulse(0.25f, 1.0f, false, 0.0f, 1);
    const auto normalImp = VehicleSuspensionDriver::computeRockingImpulse(0.10f, 1.0f, false, 1.0f, 1);
    const auto climaxImp = VehicleSuspensionDriver::computeRockingImpulse(0.10f, 2.0f, true,  1.2f, 2);
    CHECK(std::fabs(zeroImp.forceZ) < 1e-6f);
    CHECK(std::fabs(normalImp.forceZ) > 0.01f);
    CHECK(normalImp.offsetY > 0.5f);    // hood zone -> positive Y torque arm
    CHECK(climaxImp.offsetY < -0.5f);   // trunk zone -> negative Y torque arm
    CHECK(std::fabs(climaxImp.rollDeg) > 0.0f);
}

// #11: OStim NPCs / ONights (Multi-Thread) pure logic
static void testMultiThreadLogic() {
    CHECK(MultiThreadManager::computeAvailableActorBudget(8, 2, 0) == 6);
    CHECK(MultiThreadManager::computeAvailableActorBudget(8, 2, 4) == 2);
    CHECK(MultiThreadManager::computeAvailableActorBudget(8, 4, 4) == 0);
    CHECK(MultiThreadManager::computeAvailableActorBudget(8, 6, 4) == 0);

    CHECK(MultiThreadManager::isNightHour(23));
    CHECK(MultiThreadManager::isNightHour(2));
    CHECK(!MultiThreadManager::isNightHour(14));

    const float dayOutdoor  = MultiThreadManager::computeAutonomousSpawnChance(14, false);
    const float nightIndoor = MultiThreadManager::computeAutonomousSpawnChance(23, true);
    CHECK(nightIndoor > dayOutdoor + 0.35f);

    CHECK(MultiThreadManager::groupIdForSlot(0) == 1);
    CHECK(MultiThreadManager::groupIdForSlot(1) == 2);
    CHECK(MultiThreadManager::groupIdForSlot(2) == 3);
}

// #12: Social Consequences / OCrime pure logic
static void testSocialReactionsLogic() {
    SocialEvaluationInput priv{};
    priv.isPrivateLocation = true;
    priv.distanceMeters    = 5.0f;
    priv.isSexualScene     = true;
    priv.pedSeed           = 12345u;
    CHECK(SocialReactionsManager::evaluateBystanderReaction(priv) == BystanderReaction::None);

    SocialEvaluationInput farAway{};
    farAway.isPrivateLocation = false;
    farAway.distanceMeters    = 30.0f;
    farAway.pedSeed           = 42u;
    CHECK(SocialReactionsManager::evaluateBystanderReaction(farAway) == BystanderReaction::None);

    // Public scene across 100 seeds should produce all 4 distinct reactions (Watch, FilmPhone, Embarrassed, FleeReport)
    int counts[5]{};
    for (uint32_t s = 0; s < 200; ++s) {
        SocialEvaluationInput pub{};
        pub.isPrivateLocation = false;
        pub.isNight           = false;
        pub.distanceMeters    = 8.0f;
        pub.isSexualScene     = true;
        pub.pedSeed           = s + 1u;
        const auto rx = SocialReactionsManager::evaluateBystanderReaction(pub);
        counts[static_cast<int>(rx)]++;
    }
    CHECK(counts[static_cast<int>(BystanderReaction::Watch)]       > 10);
    CHECK(counts[static_cast<int>(BystanderReaction::FilmPhone)]   > 10);
    CHECK(counts[static_cast<int>(BystanderReaction::Embarrassed)] > 10);
    CHECK(counts[static_cast<int>(BystanderReaction::FleeReport)]  > 10);

    CHECK(SocialReactionsManager::computeTargetWantedLevel(0, true)  == 0);
    CHECK(SocialReactionsManager::computeTargetWantedLevel(1, true)  == 1);
    CHECK(SocialReactionsManager::computeTargetWantedLevel(3, true)  == 2);
    CHECK(SocialReactionsManager::computeTargetWantedLevel(5, false) == 0);
}

// #13: Post-Scene Aftercare state machine
static void testAftercareLogic() {
    CHECK(AftercareEngine::resolveMode(AftercareMode::Auto, "bed", 2, true)  == AftercareMode::RestSleep);
    CHECK(AftercareEngine::resolveMode(AftercareMode::Auto, "bed", 2, false) == AftercareMode::CuddleIdle);
    CHECK(AftercareEngine::resolveMode(AftercareMode::Auto, "car_backseat", 2, true) == AftercareMode::RestSleep);
    CHECK(AftercareEngine::resolveMode(AftercareMode::Auto, "none", 2, true) == AftercareMode::CuddleIdle);
    CHECK(AftercareEngine::resolveMode(AftercareMode::Auto, "none", 1, false) == AftercareMode::SmokeRelax);
    CHECK(AftercareEngine::resolveMode(AftercareMode::SmokeRelax, "bed", 2, true) == AftercareMode::SmokeRelax);

    // Verify skip() and reset() transitions
    AftercareEngine ac;
    CHECK(!ac.isActive());
    ac.skip();
    CHECK(ac.state() == AftercareState::Completed);
    ac.reset();
    CHECK(ac.state() == AftercareState::Inactive);
}

// #14: ORomance / OStim Lovers / On Demand + OProstitution NG + INI persistence
static void testRomanceAndEconomy() {
    const std::string iniPath = "/tmp/ostim_test_romance.ini";
    std::remove(iniPath.c_str());

    RomanceEconomyStore store;
    store.load(iniPath);
    CHECK(store.walletCash() == RomanceEconomyStore::kDefaultWalletCash);

    const std::string key = RomanceEconomyStore::makeNpcKey(0xCAFEBABEULL, "Lucia Partner");
    CHECK(!key.empty());

    // Initially Stranger -> invite declined
    auto inv0 = store.evaluateRomanticInvite(key, "Lucia Partner", true, false);
    CHECK(!inv0.accepted);

    // Flirt + Gift raises affinity past 25 -> invite accepted
    auto f1 = store.flirt(key, "Lucia Partner", true);
    CHECK(f1.accepted && f1.newAffinity == 12);
    auto g1 = store.giveGift(key, "Lucia Partner", true);
    CHECK(g1.accepted && g1.newAffinity == 34);
    CHECK(store.walletCash() == RomanceEconomyStore::kDefaultWalletCash - RomanceEconomyStore::kGiftCostCash);

    auto inv1 = store.evaluateRomanticInvite(key, "Lucia Partner", true, false);
    CHECK(inv1.accepted);

    // Hire NPC contract
    const int cashBeforeHire = store.walletCash();
    const int hireQuote = store.quoteHirePrice(key, ServiceLocationPref::NearestBed);
    CHECK(hireQuote > RomanceEconomyStore::kBaseHirePrice);
    auto hire = store.startHireContract(key, "Lucia Partner", true, ServiceLocationPref::NearestBed);
    CHECK(hire.accepted && store.hasActiveContract());
    CHECK(store.walletCash() == cashBeforeHire - hireQuote);
    std::string doneMsg;
    store.completeActiveContract(1, 45.0f, &doneMsg);
    CHECK(!store.hasActiveContract() && !doneMsg.empty());

    // Work as Escort contract -> earns base payout + climax/duration tip
    const int cashBeforeWork = store.walletCash();
    auto work = store.startWorkContract(key, "Lucia Partner", true, ServiceLocationPref::Vehicle);
    CHECK(work.accepted && store.hasActiveContract());
    const int earned = store.completeActiveContract(2, 40.0f, &doneMsg);
    CHECK(earned > work.cashDelta && store.walletCash() == cashBeforeWork + earned);

    // Record encounters & push to Lover/Soulmate -> hire price drops
    store.recordEncounter(key, "Lucia Partner", true, 2, 60.0f);
    store.recordEncounter(key, "Lucia Partner", true, 2, 60.0f);
    const NpcRelationship* rel = store.find(key);
    CHECK(rel != nullptr && rel->affinity >= 65 && rel->encounters == 2);
    CHECK(store.quoteHirePrice(key, ServiceLocationPref::CurrentSpot) < RomanceEconomyStore::kBaseHirePrice);

    // Public fine deduction
    const int beforeFine = store.walletCash();
    CHECK(store.applyFine(200) == 200);
    CHECK(store.walletCash() == beforeFine - 200 && store.finesPaid() == 200);

    // INI Save & Reload round-trip
    CHECK(store.save(iniPath));
    RomanceEconomyStore reloaded;
    CHECK(reloaded.load(iniPath));
    CHECK(reloaded.walletCash() == store.walletCash());
    CHECK(reloaded.totalEarned() == store.totalEarned());
    CHECK(reloaded.finesPaid() == 200);
    CHECK(reloaded.contractsCompleted() == 2);
    const NpcRelationship* r2 = reloaded.find(key);
    CHECK(r2 != nullptr && r2->affinity == rel->affinity && r2->encounters == 2 && r2->giftsGiven == 1);
    std::remove(iniPath.c_str());
}

// #15: Private Archive / OTracker + Memory Screenshot BMP + INI persistence
static void testPrivateArchive() {
    const std::string baseDir = "/tmp/ostim_test_archive_dir";
    CreateDirectoryA(baseDir.c_str(), nullptr);
    const std::string iniPath = baseDir + "/private_archive.ini";
    std::remove(iniPath.c_str());

    PrivateArchiveStore arch;
    arch.load(iniPath);

    std::string shotPath;
    CHECK(arch.captureMemoryScreenshot(baseDir, "climax_test", shotPath));
    CHECK(!shotPath.empty());
    {
        std::ifstream bmp(shotPath, std::ios::binary);
        CHECK(bmp.is_open());
        char sig[2]{};
        bmp.read(sig, 2);
        CHECK(sig[0] == 'B' && sig[1] == 'M');
    }

    arch.recordCompletedEncounter({"Alice"}, "Cowgirl", "bed", 2, 125, 2, shotPath);
    arch.recordCompletedEncounter({"Alice"}, "Cowgirl", "car_hood", 2, 95, 1, "");
    arch.recordCompletedEncounter({"Bob", "Chloe"}, "Threesome", "bed", 3, 180, 3, "");

    const ArchiveSummary sum = arch.buildSummary(5);
    CHECK(sum.totalScenes == 3);
    CHECK(sum.coupleScenes == 2 && sum.groupScenes == 1 && sum.soloScenes == 0);
    CHECK(sum.totalClimaxes == 6);
    CHECK(sum.totalDurationSec == 400);
    CHECK(sum.screenshotsCaptured == 1);
    CHECK(sum.favoriteScene == "Cowgirl");
    CHECK(sum.favoriteFurniture == "bed");
    CHECK(sum.favoritePartner == "Alice");
    CHECK(sum.recentDiary.size() == 3);
    CHECK(sum.recentDiary[0].sceneName == "Threesome");  // newest first

    CHECK(arch.save(iniPath));
    PrivateArchiveStore reloaded;
    CHECK(reloaded.load(iniPath));
    const ArchiveSummary sum2 = reloaded.buildSummary(5);
    CHECK(sum2.totalScenes == 3 && sum2.totalClimaxes == 6 && sum2.favoriteScene == "Cowgirl");
    CHECK(sum2.recentDiary.size() == 3 && sum2.recentDiary[0].partners == "Bob, Chloe");

    std::remove(shotPath.c_str());
    std::remove(iniPath.c_str());
}

// #16: OEquip / Strapons & Scene Props
static void testEquipProps() {
    SceneNode ffNode{};
    ffNode.id          = "ff_cowgirl_strapon";
    ffNode.displayName = "FF Cowgirl";
    ffNode.tags        = {"strapon", "blindfold", "vibrator"};
    SceneActionRef act{};
    act.type   = "vaginalsex";
    act.actor  = 0;
    act.target = 1;
    ffNode.actions.push_back(act);

    // F+F penetrating role -> female actor 0 auto-equips strapon
    const auto ffSlots = EquipPropsManager::detectStraponSlots(&ffNode, {true, true});
    CHECK(ffSlots.size() == 1 && ffSlots[0] == 0);

    // M+F penetrating role -> male actor 0 does NOT equip strapon (fallback tag hits female actor 1 only if tagged)
    SceneNode mfNode{};
    mfNode.id = "mf_missionary";
    mfNode.actions.push_back(act);
    const auto mfSlots = EquipPropsManager::detectStraponSlots(&mfNode, {false, true});
    CHECK(mfSlots.empty());

    // Pegging (F penetrates M) -> female actor 0 equips strapon
    const auto pegSlots = EquipPropsManager::detectStraponSlots(&mfNode, {true, false});
    CHECK(pegSlots.size() == 1 && pegSlots[0] == 0);

    // Oral receiving strapon in F+F (actor 1 blows female actor 0)
    SceneNode bjNode{};
    SceneActionRef bj{};
    bj.type   = "blowjob";
    bj.actor  = 1;
    bj.target = 0;
    bjNode.actions.push_back(bj);
    const auto bjSlots = EquipPropsManager::detectStraponSlots(&bjNode, {true, true});
    CHECK(bjSlots.size() == 1 && bjSlots[0] == 0);

    // Tag-driven props detection
    const auto props = EquipPropsManager::detectSceneTagProps(&ffNode);
    CHECK(props.size() == 2);  // Toy + Blindfold

    // Custom oequip_props.ini loader
    const std::string propIni = "/tmp/ostim_test_props.ini";
    {
        std::ofstream f(propIni, std::ios::trunc);
        f << "strapon=0x1122334455667788|11816|0.01|0.12|-0.03|5.0|0.0|0.0\n";
    }
    EquipPropsManager mgr;
    CHECK(mgr.loadPropConfig(propIni));
    CHECK(mgr.definitions()[0].modelKey == 0x1122334455667788ULL);
    CHECK(std::fabs(mgr.definitions()[0].offset.y - 0.12f) < 1e-4f);
    std::remove(propIni.c_str());

    // Runtime strapon callback toggle + clearAll cleanup
    Ped p0{}; p0.a = 101;
    Ped p1{}; p1.a = 102;
    bool skelStrapon[2]{false, false};
    auto cb = [&](Ped p, bool on) {
        if (p == p0) skelStrapon[0] = on;
        if (p == p1) skelStrapon[1] = on;
    };
    mgr.syncForSceneNode(&ffNode, {p0, p1}, {true, true}, true, true, cb);
    CHECK(mgr.isStraponActiveForSlot(0) && skelStrapon[0] && !skelStrapon[1]);
    CHECK(!mgr.activeProps().empty());
    mgr.clearAll(cb);
    CHECK(!mgr.isStraponActiveForSlot(0) && !skelStrapon[0] && mgr.activeProps().empty());
}

#ifdef OSTIM_PENGVIN
static void testPengvinAssetDiscovery() {
    namespace fs = std::filesystem;
    std::string tmp = (fs::temp_directory_path() / "ostim-layout-XXXXXX").string();
    CHECK(mkdtemp(tmp.data()) != nullptr);
    const fs::path root(tmp);
    const auto mod = root / "mods" / "plugin";
    soDir = (root / "bin" / "plugin").string();
    hostDataDir = (root / "user").string();
    auto expect = [&](const fs::path& assets) {
        fs::create_directories(assets / "animations");
        OStimConfig cfg{};
        cfg.resolveDataDir(mod.string());
        CHECK(cfg.dataDir == assets.string());
        fs::remove(assets / "animations");
    };
    expect(mod);
    for (const char* name : {"OStimGTA", "ostimgta", "OstimGTA", "OStim", "ostim"}) {
        expect(mod / name);
    }
    expect(fs::path(soDir) / "OStimGTA");
    expect(soDir);
    expect(hostDataDir);
    expect(fs::path(hostDataDir) / "ostimgta");
    expect(mod.parent_path() / "OStimGTA");
    expect(fs::path(soDir).parent_path() / "OStimGTA");
    soDir.clear();
    hostDataDir.clear();
    fs::remove_all(root);
}
#endif

// Config [LivingWorld] round-trip test
static void testConfigLivingWorldIni() {
    const std::string cfgDir = "/tmp/ostim_test_cfg_dir";
    CreateDirectoryA(cfgDir.c_str(), nullptr);
    const std::string iniFile = cfgDir + "/OStimGTA.ini";
    std::remove(iniFile.c_str());

    OStimConfig c1{};
    c1.iniPath                = iniFile;
    c1.enableBgNpcScenes      = true;
    c1.bgNpcMaxThreads        = 3;
    c1.bgNpcSpawnIntervalSec  = 25.0f;
    c1.privateMode            = true;
    c1.publicFineAmount       = 450;
    c1.aftercareMode          = 3;
    c1.aftercareDurationSec   = 12.5f;
    c1.archiveAutoScreenshot  = false;
    c1.vehicleRockingStrength = 1.65f;
    CHECK(c1.saveToIni());

    OStimConfig c2{};
    CHECK(c2.loadFromIni(cfgDir, cfgDir));
    CHECK(c2.enableBgNpcScenes == true);
    CHECK(c2.bgNpcMaxThreads == 3);
    CHECK(std::fabs(c2.bgNpcSpawnIntervalSec - 25.0f) < 1e-3f);
    CHECK(c2.privateMode == true);
    CHECK(c2.publicFineAmount == 450);
    CHECK(c2.aftercareMode == 3);
    CHECK(std::fabs(c2.aftercareDurationSec - 12.5f) < 1e-3f);
    CHECK(c2.archiveAutoScreenshot == false);
    CHECK(std::fabs(c2.vehicleRockingStrength - 1.65f) < 1e-3f);

    c2.resetGameplayDefaults();
    CHECK(c2.enableBgNpcScenes == false);
    CHECK(c2.privateMode == false);
    CHECK(c2.publicFineAmount == 200);
    std::remove(iniFile.c_str());
}

int main() {
    testVehicleFurnitureAndRocking();
    testMultiThreadLogic();
    testSocialReactionsLogic();
    testAftercareLogic();
    testRomanceAndEconomy();
    testPrivateArchive();
    testEquipProps();
    testConfigLivingWorldIni();
#ifdef OSTIM_PENGVIN
    testPengvinAssetDiscovery();
#endif
    std::cout << "[PASS] All Block 5 Living World unit tests passed (" << g_passed << " assertions).\n";
    return 0;
}
