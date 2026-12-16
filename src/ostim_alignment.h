// src/ostim_alignment.h — Per-(combo, sceneId, actorSlot) actor alignment offset persistence.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "json_mini.h"

namespace ostim {

struct ActorAlign {
    float x             = 0.0f;  // meters (character/anchor local right)
    float y             = 0.0f;  // meters (character/anchor local forward)
    float z             = 0.0f;  // meters (world up)
    float rotDeg        = 0.0f;  // degrees yaw offset
    float scale         = 1.0f;  // relative scale multiplier
    int   sosBendOffset = 0;     // male genital bend offset (-10..+9 effective)

    bool isDefault() const {
        return std::fabs(x) < 1e-4f &&
               std::fabs(y) < 1e-4f &&
               std::fabs(z) < 1e-4f &&
               std::fabs(rotDeg) < 1e-3f &&
               std::fabs(scale - 1.0f) < 1e-4f &&
               sosBendOffset == 0;
    }
};

class AlignmentDB {
public:
    static std::string makeComboKey(const std::vector<bool>& actorIsFemale) {
        std::string s = std::to_string(actorIsFemale.size()) + "_";
        for (bool fem : actorIsFemale) {
            s.push_back(fem ? 'F' : 'M');
        }
        return s;
    }

    bool load(const std::string& path) {
        JsonValue root;
        if (!loadJsonFile(path, root) || !root.isObject()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mtx_);
        entries_.clear();
        const JsonValue* combos = root.find("alignments");
        if (!combos || !combos->isObject()) combos = &root;

        for (const auto& comboKv : combos->asObject()) {
            if (!comboKv.second.isObject()) continue;
            const std::string combo = comboKv.first;
            for (const auto& sceneKv : comboKv.second.asObject()) {
                if (!sceneKv.second.isObject()) continue;
                const std::string scene = lowerCopy(sceneKv.first);
                for (const auto& slotKv : sceneKv.second.asObject()) {
                    if (!slotKv.second.isObject()) continue;
                    int slot = -1;
                    try {
                        slot = std::stoi(slotKv.first);
                    } catch (...) {
                        continue;
                    }
                    if (slot < 0) continue;
                    ActorAlign a{};
                    a.x             = slotKv.second["x"].asFloat(0.0f);
                    a.y             = slotKv.second["y"].asFloat(0.0f);
                    a.z             = slotKv.second["z"].asFloat(0.0f);
                    a.rotDeg        = slotKv.second["rotDeg"].asFloat(0.0f);
                    a.scale         = std::clamp(slotKv.second["scale"].asFloat(1.0f), 0.5f, 1.5f);
                    a.sosBendOffset = std::clamp(slotKv.second["sosBend"].asInt(0), -19, 19);
                    if (!a.isDefault()) {
                        entries_[combo][scene][slot] = a;
                    }
                }
            }
        }
        dirty_ = false;
        return true;
    }

    bool save(const std::string& path) const {
        JsonValue root = JsonValue::object();
        root["version"] = 1;
        JsonValue aligns = JsonValue::object();

        {
            std::lock_guard<std::mutex> lock(mtx_);
            for (const auto& comboKv : entries_) {
                JsonValue sceneObj = JsonValue::object();
                for (const auto& sceneKv : comboKv.second) {
                    JsonValue slotObj = JsonValue::object();
                    for (const auto& slotKv : sceneKv.second) {
                        const ActorAlign& a = slotKv.second;
                        if (a.isDefault()) continue;
                        JsonValue av = JsonValue::object();
                        av["x"]       = a.x;
                        av["y"]       = a.y;
                        av["z"]       = a.z;
                        av["rotDeg"]  = a.rotDeg;
                        av["scale"]   = a.scale;
                        av["sosBend"] = a.sosBendOffset;
                        slotObj[std::to_string(slotKv.first)] = std::move(av);
                    }
                    if (!slotObj.empty()) {
                        sceneObj[sceneKv.first] = std::move(slotObj);
                    }
                }
                if (!sceneObj.empty()) {
                    aligns[comboKv.first] = std::move(sceneObj);
                }
            }
        }

        root["alignments"] = std::move(aligns);
        const bool ok = saveJsonFile(path, root, 2);
        if (ok) {
            std::lock_guard<std::mutex> lock(mtx_);
            dirty_ = false;
        }
        return ok;
    }

    ActorAlign get(const std::string& combo, const std::string& sceneId, int slot) const {
        std::lock_guard<std::mutex> lock(mtx_);
        auto itC = entries_.find(combo);
        if (itC == entries_.end()) return {};
        auto itS = itC->second.find(lowerCopy(sceneId));
        if (itS == itC->second.end()) return {};
        auto itA = itS->second.find(slot);
        return (itA != itS->second.end()) ? itA->second : ActorAlign{};
    }

    void set(const std::string& combo, const std::string& sceneId, int slot, const ActorAlign& a) {
        if (slot < 0) return;
        std::lock_guard<std::mutex> lock(mtx_);
        const std::string sc = lowerCopy(sceneId);
        if (a.isDefault()) {
            resetUnlocked(combo, sc, slot);
        } else {
            ActorAlign clamped = a;
            clamped.scale         = std::clamp(clamped.scale, 0.5f, 1.5f);
            clamped.sosBendOffset = std::clamp(clamped.sosBendOffset, -19, 19);
            entries_[combo][sc][slot] = clamped;
        }
        dirty_ = true;
    }

    void reset(const std::string& combo, const std::string& sceneId, int slot) {
        std::lock_guard<std::mutex> lock(mtx_);
        resetUnlocked(combo, lowerCopy(sceneId), slot);
        dirty_ = true;
    }

    void resetScene(const std::string& combo, const std::string& sceneId) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto itC = entries_.find(combo);
        if (itC == entries_.end()) return;
        itC->second.erase(lowerCopy(sceneId));
        if (itC->second.empty()) entries_.erase(itC);
        dirty_ = true;
    }

    bool dirty() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return dirty_;
    }

    void clearDirty() {
        std::lock_guard<std::mutex> lock(mtx_);
        dirty_ = false;
    }

private:
    using SlotMap  = std::map<int, ActorAlign>;
    using SceneMap = std::map<std::string, SlotMap>;
    using ComboMap = std::map<std::string, SceneMap>;

    mutable std::mutex mtx_;
    ComboMap           entries_;
    mutable bool       dirty_ = false;

    static std::string lowerCopy(std::string s) {
        for (char& c : s) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return s;
    }

    void resetUnlocked(const std::string& combo, const std::string& sceneLower, int slot) {
        auto itC = entries_.find(combo);
        if (itC == entries_.end()) return;
        auto itS = itC->second.find(sceneLower);
        if (itS == itC->second.end()) return;
        itS->second.erase(slot);
        if (itS->second.empty()) itC->second.erase(itS);
        if (itC->second.empty()) entries_.erase(itC);
    }
};

}  // namespace ostim
