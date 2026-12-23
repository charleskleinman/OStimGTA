// src/romance_economy.h — Block 5 #14: ORomance / OStim Lovers / On Demand + OProstitution NG.
// Persistent per-NPC affinity/relationship progression, memory of past encounters, flirt/gift/invite actions,
// and in-game escort economy (hire NPCs for cash or earn cash as escort with location choice).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "config.h"

namespace ostim {

enum class RelationshipTier : uint8_t {
    Hostile      = 0,  // < -15
    Stranger     = 1,  // -15 .. 14
    Acquaintance = 2,  // 15 .. 39
    Flirt        = 3,  // 40 .. 64
    Lover        = 4,  // 65 .. 89
    Soulmate     = 5   // 90 .. 100
};

enum class ServiceLocationPref : uint8_t {
    CurrentSpot = 0,
    NearestBed  = 1,
    Vehicle     = 2
};

enum class ActiveContractType : uint8_t {
    None        = 0,
    HireNpc     = 1,  // player paid NPC
    WorkEscort  = 2   // player earns cash from NPC client
};

struct NpcRelationship {
    std::string npcKey;
    std::string displayName;
    bool        isFemale      = true;
    int         affinity      = 0;     // -100 .. +100
    int         encounters    = 0;
    int         orgasmsShared = 0;
    int         giftsGiven    = 0;
    int         flirtsCount   = 0;
    int64_t     lastSeenUtc   = 0;

    RelationshipTier tier() const {
        if (affinity < -15) return RelationshipTier::Hostile;
        if (affinity < 15)  return RelationshipTier::Stranger;
        if (affinity < 40)  return RelationshipTier::Acquaintance;
        if (affinity < 65)  return RelationshipTier::Flirt;
        if (affinity < 90)  return RelationshipTier::Lover;
        return RelationshipTier::Soulmate;
    }

    static const char* tierName(RelationshipTier t) {
        switch (t) {
            case RelationshipTier::Hostile:      return "Hostile";
            case RelationshipTier::Stranger:     return "Stranger";
            case RelationshipTier::Acquaintance: return "Acquaintance";
            case RelationshipTier::Flirt:        return "Flirt";
            case RelationshipTier::Lover:        return "Lover";
            case RelationshipTier::Soulmate:     return "Soulmate";
            default:                             return "Stranger";
        }
    }
};

struct ServiceContract {
    ActiveContractType  type         = ActiveContractType::None;
    std::string         npcKey;
    std::string         npcName;
    int                 agreedCash   = 0;
    ServiceLocationPref locationPref = ServiceLocationPref::CurrentSpot;
    bool                settled      = false;
};

struct RomanceActionResult {
    bool        accepted      = false;
    int         affinityDelta = 0;
    int         newAffinity   = 0;
    int         cashDelta     = 0;
    std::string message;
};

class RomanceEconomyStore {
public:
    static constexpr int kDefaultWalletCash = 2500;
    static constexpr int kGiftCostCash      = 120;
    static constexpr int kBaseHirePrice     = 250;
    static constexpr int kBaseEscortPay     = 320;

    static std::string makeNpcKey(uint64_t modelKey, const std::string& customName = {}) {
        char buf[64];
        if (!customName.empty()) {
            std::string clean;
            for (char c : customName) {
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-') {
                    clean.push_back(c);
                } else if (c == ' ') {
                    clean.push_back('_');
                }
            }
            if (!clean.empty()) {
                std::snprintf(buf, sizeof(buf), "N_%s_%08llX",
                              clean.substr(0, 24).c_str(),
                              static_cast<unsigned long long>(modelKey & 0xFFFFFFFFull));
                return buf;
            }
        }
        std::snprintf(buf, sizeof(buf), "M_%016llX", static_cast<unsigned long long>(modelKey));
        return buf;
    }

    static std::string sanitizeIniValue(std::string s) {
        for (char& c : s) {
            if (c == '\r' || c == '\n' || c == '|' || c == '=') c = ' ';
        }
        return s;
    }

    int walletCash() const { return walletCash_; }
    int totalEarned() const { return totalEarned_; }
    int totalSpent() const { return totalSpent_; }
    int contractsCompleted() const { return contractsCompleted_; }
    int finesPaid() const { return finesPaid_; }
    const ServiceContract& activeContract() const { return activeContract_; }
    bool hasActiveContract() const { return activeContract_.type != ActiveContractType::None && !activeContract_.settled; }

    int knownNpcCount() const { return static_cast<int>(relations_.size()); }
    int loverCount() const {
        int c = 0;
        for (const auto& kv : relations_) {
            const auto t = kv.second.tier();
            if (t == RelationshipTier::Lover || t == RelationshipTier::Soulmate) ++c;
        }
        return c;
    }

    NpcRelationship getOrCreate(const std::string& npcKey, const std::string& displayName, bool isFemale) {
        auto it = relations_.find(npcKey);
        if (it == relations_.end()) {
            NpcRelationship r{};
            r.npcKey      = npcKey;
            r.displayName = displayName.empty() ? npcKey : displayName;
            r.isFemale    = isFemale;
            r.lastSeenUtc = static_cast<int64_t>(std::time(nullptr));
            it = relations_.emplace(npcKey, std::move(r)).first;
        } else if (!displayName.empty() && it->second.displayName.empty()) {
            it->second.displayName = displayName;
        }
        return it->second;
    }

    const NpcRelationship* find(const std::string& npcKey) const {
        auto it = relations_.find(npcKey);
        return (it != relations_.end()) ? &it->second : nullptr;
    }

    // ---- ORomance / OStim Lovers Actions ----
    RomanceActionResult flirt(const std::string& npcKey, const std::string& displayName, bool isFemale) {
        RomanceActionResult res{};
        NpcRelationship& r = ensureRef(npcKey, displayName, isFemale);
        const int gain = (r.affinity >= 65) ? 8 : 12;
        r.affinity     = std::clamp(r.affinity + gain, -100, 100);
        r.flirtsCount += 1;
        r.lastSeenUtc  = static_cast<int64_t>(std::time(nullptr));
        dirty_         = true;

        res.accepted      = true;
        res.affinityDelta = gain;
        res.newAffinity   = r.affinity;
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Flirted with %s (+%d -> %d, %s)",
                      r.displayName.c_str(), gain, r.affinity, NpcRelationship::tierName(r.tier()));
        res.message = buf;
        return res;
    }

    RomanceActionResult giveGift(const std::string& npcKey, const std::string& displayName, bool isFemale) {
        RomanceActionResult res{};
        if (walletCash_ < kGiftCostCash) {
            res.accepted = false;
            res.message  = "Not enough cash for gift ($120)";
            return res;
        }
        NpcRelationship& r = ensureRef(npcKey, displayName, isFemale);
        walletCash_   -= kGiftCostCash;
        totalSpent_   += kGiftCostCash;
        const int gain = 22;
        r.affinity     = std::clamp(r.affinity + gain, -100, 100);
        r.giftsGiven  += 1;
        r.lastSeenUtc  = static_cast<int64_t>(std::time(nullptr));
        dirty_         = true;

        res.accepted      = true;
        res.affinityDelta = gain;
        res.newAffinity   = r.affinity;
        res.cashDelta     = -kGiftCostCash;
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Gift to %s (-$%d, +%d -> %d, %s)",
                      r.displayName.c_str(), kGiftCostCash, gain, r.affinity, NpcRelationship::tierName(r.tier()));
        res.message = buf;
        return res;
    }

    // OStim On Demand romantic invite check: succeeds cleanly at affinity >= 25 (or always if bypassCheck=true)
    RomanceActionResult evaluateRomanticInvite(const std::string& npcKey,
                                               const std::string& displayName,
                                               bool isFemale,
                                               bool bypassCheck = false) {
        RomanceActionResult res{};
        NpcRelationship& r = ensureRef(npcKey, displayName, isFemale);
        res.newAffinity = r.affinity;
        if (bypassCheck || r.affinity >= 25) {
            res.accepted = true;
            res.message  = r.displayName + " accepted your invite!";
        } else {
            res.accepted = false;
            char buf[128];
            std::snprintf(buf, sizeof(buf), "%s declined (affinity %d/25 — flirt, gift, or hire)",
                          r.displayName.c_str(), r.affinity);
            res.message = buf;
        }
        return res;
    }

    void recordEncounter(const std::string& npcKey,
                         const std::string& displayName,
                         bool isFemale,
                         int orgasmsCount,
                         float durationSec) {
        if (npcKey.empty()) return;
        NpcRelationship& r = ensureRef(npcKey, displayName, isFemale);
        r.encounters    += 1;
        r.orgasmsShared += std::max(0, orgasmsCount);
        const int bonus  = 10 + std::min(15, std::max(0, orgasmsCount) * 6) + (durationSec >= 30.0f ? 5 : 0);
        r.affinity       = std::clamp(r.affinity + bonus, -100, 100);
        r.lastSeenUtc    = static_cast<int64_t>(std::time(nullptr));
        dirty_           = true;
    }

    // ---- OProstitution NG Economy ----
    int quoteHirePrice(const std::string& npcKey, ServiceLocationPref loc) const {
        int price = kBaseHirePrice;
        if (loc == ServiceLocationPref::NearestBed) price += 100;
        else if (loc == ServiceLocationPref::Vehicle) price += 50;
        if (const NpcRelationship* r = find(npcKey)) {
            if (r->tier() == RelationshipTier::Soulmate) price = 0;
            else if (r->tier() == RelationshipTier::Lover) price = price / 2;
            else if (r->tier() == RelationshipTier::Flirt) price = (price * 3) / 4;
        }
        return std::max(0, price);
    }

    int quoteEscortPayout(const std::string& npcKey, ServiceLocationPref loc) const {
        int pay = kBaseEscortPay;
        if (loc == ServiceLocationPref::NearestBed) pay += 140;
        else if (loc == ServiceLocationPref::Vehicle) pay += 70;
        if (const NpcRelationship* r = find(npcKey)) {
            pay += std::min(250, r->encounters * 25 + std::max(0, r->affinity));
        }
        return pay;
    }

    RomanceActionResult startHireContract(const std::string& npcKey,
                                          const std::string& displayName,
                                          bool isFemale,
                                          ServiceLocationPref loc) {
        RomanceActionResult res{};
        const int price = quoteHirePrice(npcKey, loc);
        if (walletCash_ < price) {
            res.accepted = false;
            char buf[96];
            std::snprintf(buf, sizeof(buf), "Insufficient cash (need $%d, have $%d)", price, walletCash_);
            res.message = buf;
            return res;
        }
        NpcRelationship& r = ensureRef(npcKey, displayName, isFemale);
        walletCash_ -= price;
        totalSpent_ += price;

        activeContract_              = ServiceContract{};
        activeContract_.type         = ActiveContractType::HireNpc;
        activeContract_.npcKey       = npcKey;
        activeContract_.npcName      = r.displayName;
        activeContract_.agreedCash   = price;
        activeContract_.locationPref = loc;
        activeContract_.settled      = false;
        dirty_                       = true;

        res.accepted    = true;
        res.cashDelta   = -price;
        res.newAffinity = r.affinity;
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Hired %s for $%d", r.displayName.c_str(), price);
        res.message = buf;
        return res;
    }

    RomanceActionResult startWorkContract(const std::string& npcKey,
                                          const std::string& displayName,
                                          bool isFemale,
                                          ServiceLocationPref loc) {
        RomanceActionResult res{};
        NpcRelationship& r = ensureRef(npcKey, displayName, isFemale);
        const int payout = quoteEscortPayout(npcKey, loc);

        activeContract_              = ServiceContract{};
        activeContract_.type         = ActiveContractType::WorkEscort;
        activeContract_.npcKey       = npcKey;
        activeContract_.npcName      = r.displayName;
        activeContract_.agreedCash   = payout;
        activeContract_.locationPref = loc;
        activeContract_.settled      = false;
        dirty_                       = true;

        res.accepted    = true;
        res.newAffinity = r.affinity;
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Client %s agreed to pay $%d on completion", r.displayName.c_str(), payout);
        res.message = buf;
        return res;
    }

    // Settles active escort/hire contract when scene completes. Returns payout (>0 if earned).
    int completeActiveContract(int totalClimaxes, float durationSec, std::string* outMsg = nullptr) {
        if (!hasActiveContract()) return 0;
        activeContract_.settled = true;
        contractsCompleted_    += 1;
        int payout = 0;

        if (activeContract_.type == ActiveContractType::WorkEscort) {
            const int tip = (totalClimaxes > 0 ? 60 * std::min(3, totalClimaxes) : 0) +
                            (durationSec >= 25.0f ? 40 : 0);
            payout        = activeContract_.agreedCash + tip;
            walletCash_  += payout;
            totalEarned_ += payout;
            if (outMsg) {
                char buf[128];
                std::snprintf(buf, sizeof(buf), "Escort job complete! Earned $%d (+%d tip)", payout, tip);
                *outMsg = buf;
            }
        } else if (activeContract_.type == ActiveContractType::HireNpc) {
            if (outMsg) {
                *outMsg = "Date with " + activeContract_.npcName + " completed";
            }
        }
        activeContract_ = ServiceContract{};
        dirty_          = true;
        return payout;
    }

    void cancelActiveContract() {
        activeContract_ = ServiceContract{};
    }

    int applyFine(int fineAmount) {
        if (fineAmount <= 0) return 0;
        const int deducted = std::min(walletCash_, fineAmount);
        walletCash_ -= deducted;
        finesPaid_  += deducted;
        dirty_       = true;
        return deducted;
    }

    // ---- INI Persistence (<dataDir>/romance_data.ini) ----
    bool load(const std::string& filePath) {
        filePath_ = filePath;
        relations_.clear();
        walletCash_         = kDefaultWalletCash;
        totalEarned_        = 0;
        totalSpent_         = 0;
        contractsCompleted_ = 0;
        finesPaid_          = 0;

        std::ifstream f(filePath);
        if (!f.is_open()) return false;

        std::string section;
        std::string line;
        while (std::getline(f, line)) {
            std::string s = OStimConfig::trim(line);
            if (s.empty() || s[0] == ';' || s[0] == '#') continue;
            if (s.front() == '[' && s.back() == ']') {
                section = OStimConfig::toUpperAscii(OStimConfig::trim(s.substr(1, s.size() - 2)));
                continue;
            }
            const size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = OStimConfig::trim(s.substr(0, eq));
            const std::string val = OStimConfig::trim(s.substr(eq + 1));

            if (section == "ECONOMY") {
                const std::string ku = OStimConfig::toUpperAscii(key);
                if      (ku == "WALLETCASH")         walletCash_         = OStimConfig::parseInt(val, walletCash_, 0, 99999999);
                else if (ku == "TOTALEARNED")        totalEarned_        = OStimConfig::parseInt(val, totalEarned_, 0, 99999999);
                else if (ku == "TOTALSPENT")         totalSpent_         = OStimConfig::parseInt(val, totalSpent_, 0, 99999999);
                else if (ku == "CONTRACTSCOMPLETED") contractsCompleted_ = OStimConfig::parseInt(val, contractsCompleted_, 0, 99999999);
                else if (ku == "FINESPAID")          finesPaid_          = OStimConfig::parseInt(val, finesPaid_, 0, 99999999);
            } else if (section == "RELATIONSHIPS") {
                // Format: key=name|isFemale|affinity|encounters|orgasms|gifts|flirts|lastSeen
                std::vector<std::string> parts;
                std::stringstream ss(val);
                std::string tok;
                while (std::getline(ss, tok, '|')) parts.push_back(tok);
                if (parts.size() >= 7) {
                    NpcRelationship r{};
                    r.npcKey        = key;
                    r.displayName   = parts[0];
                    r.isFemale      = (parts[1] != "0");
                    r.affinity      = OStimConfig::parseInt(parts[2], 0, -100, 100);
                    r.encounters    = OStimConfig::parseInt(parts[3], 0, 0, 100000);
                    r.orgasmsShared = OStimConfig::parseInt(parts[4], 0, 0, 100000);
                    r.giftsGiven    = OStimConfig::parseInt(parts[5], 0, 0, 100000);
                    r.flirtsCount   = OStimConfig::parseInt(parts[6], 0, 0, 100000);
                    if (parts.size() >= 8) {
                        r.lastSeenUtc = std::strtoll(parts[7].c_str(), nullptr, 10);
                    }
                    relations_[key] = std::move(r);
                }
            }
        }
        dirty_ = false;
        return true;
    }

    bool save(const std::string& pathOverride = {}) {
        const std::string out = pathOverride.empty() ? filePath_ : pathOverride;
        if (out.empty()) return false;
        std::ofstream f(out, std::ios::trunc);
        if (!f.is_open()) return false;

        f << "; OStimGTA Romance & Economy Store (Block 5 #14)\n\n";
        f << "[Economy]\n";
        f << "walletCash="         << walletCash_         << "\n";
        f << "totalEarned="        << totalEarned_        << "\n";
        f << "totalSpent="         << totalSpent_         << "\n";
        f << "contractsCompleted=" << contractsCompleted_ << "\n";
        f << "finesPaid="          << finesPaid_          << "\n\n";

        f << "[Relationships]\n";
        for (const auto& kv : relations_) {
            const NpcRelationship& r = kv.second;
            f << kv.first << "="
              << sanitizeIniValue(r.displayName) << "|"
              << (r.isFemale ? 1 : 0) << "|"
              << r.affinity << "|"
              << r.encounters << "|"
              << r.orgasmsShared << "|"
              << r.giftsGiven << "|"
              << r.flirtsCount << "|"
              << static_cast<long long>(r.lastSeenUtc) << "\n";
        }
        dirty_ = false;
        return true;
    }

    bool saveIfDirty() {
        return dirty_ ? save() : true;
    }

private:
    NpcRelationship& ensureRef(const std::string& npcKey, const std::string& displayName, bool isFemale) {
        auto it = relations_.find(npcKey);
        if (it == relations_.end()) {
            NpcRelationship r{};
            r.npcKey      = npcKey;
            r.displayName = displayName.empty() ? npcKey : displayName;
            r.isFemale    = isFemale;
            r.lastSeenUtc = static_cast<int64_t>(std::time(nullptr));
            it = relations_.emplace(npcKey, std::move(r)).first;
        }
        return it->second;
    }

    std::string filePath_;
    int         walletCash_         = kDefaultWalletCash;
    int         totalEarned_        = 0;
    int         totalSpent_         = 0;
    int         contractsCompleted_ = 0;
    int         finesPaid_          = 0;
    bool        dirty_              = false;

    ServiceContract                      activeContract_{};
    std::map<std::string, NpcRelationship> relations_;
};

}  // namespace ostim
