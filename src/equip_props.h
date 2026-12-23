// src/equip_props.h — Block 5 #16: OEquip / Strapons & Scene Props.
// Auto-equips strapon on female actors occupying penetrating/oral-receiving roles (F+F / pegging),
// attaches tag-driven scene props/toys/accessories to actor bones (with optional custom model keys
// loaded from <dataDir>/oequip_props.ini), and guarantees clean removal on stage/scene end.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "config.h"
#include "natives.h"
#include "ostim_graph.h"

namespace ostim {

enum class ScenePropKind : uint8_t {
    Strapon   = 0,
    Toy       = 1,
    Blindfold = 2,
    Handcuffs = 3,
    Cigarette = 4,
    Drink     = 5
};

struct PropDefinition {
    ScenePropKind kind     = ScenePropKind::Strapon;
    std::string   id;        // "strapon", "toy", "blindfold", "handcuffs", "cigarette", "drink"
    std::string   label;
    uint64_t      modelKey = 0;          // 64-bit GTA VI model key (configurable via oequip_props.ini)
    int           boneTag  = 11816;      // GTA bone tag: 11816=SKEL_Pelvis, 57005=SKEL_R_Hand, 31086=SKEL_Head
    Vector3       offset{};
    Vector3       rotDeg{};
};

struct AttachedPropInstance {
    Ped           actor{};
    int           actorSlot = 0;
    ScenePropKind kind      = ScenePropKind::Strapon;
    std::string   id;
    Object        object{};
    bool          manualOverride = false;
};

class EquipPropsManager {
public:
    EquipPropsManager() {
        initBuiltInDefs();
    }

    // ---- Pure-logic detectors (unit-testable offline) ----
    // Detects which actor slots need a strapon equipped: any female actor whose scene role
    // is penetrating (vaginal/anal/pegging) or receiving oral/handjob/boobjob in F+F / pegging.
    static std::vector<int> detectStraponSlots(const SceneNode* node,
                                               const std::vector<bool>& actorIsFemale) {
        std::vector<int> slots;
        if (!node || actorIsFemale.empty()) return slots;

        auto markSlot = [&](int idx) {
            if (idx < 0 || idx >= static_cast<int>(actorIsFemale.size())) return;
            if (!actorIsFemale[static_cast<size_t>(idx)]) return;  // only female actors equip strapon
            if (std::find(slots.begin(), slots.end(), idx) == slots.end()) {
                slots.push_back(idx);
            }
        };

        // 1. Inspect explicit OStim actions
        for (const SceneActionRef& act : node->actions) {
            const std::string t = strutil::toLower(act.type);
            if (t.find("vaginalsex") != std::string::npos ||
                t.find("analsex") != std::string::npos ||
                t.find("pegging") != std::string::npos ||
                t.find("strapon") != std::string::npos ||
                t.find("thighjob") != std::string::npos ||
                t.find("boobjob") != std::string::npos ||
                t.find("footjob") != std::string::npos ||
                t.find("handjob") != std::string::npos ||
                t.find("blowjob") != std::string::npos ||
                t.find("deepthroat") != std::string::npos) {
                if (t.find("blowjob") != std::string::npos ||
                    t.find("deepthroat") != std::string::npos ||
                    t.find("handjob") != std::string::npos ||
                    t.find("footjob") != std::string::npos ||
                    t.find("boobjob") != std::string::npos) {
                    // Performer gives oral/handjob to target's penis/strapon
                    markSlot(act.target);
                } else {
                    // Performer penetrates target
                    markSlot(act.actor);
                }
            }
        }

        // 2. Fallback: scene tags mentioning strapon / pegging
        for (const std::string& tag : node->tags) {
            const std::string tl = strutil::toLower(tag);
            if (tl == "strapon" || tl == "pegging") {
                for (size_t i = 0; i < actorIsFemale.size(); ++i) {
                    if (actorIsFemale[i]) {
                        markSlot(static_cast<int>(i));
                        break;
                    }
                }
            }
        }

        std::sort(slots.begin(), slots.end());
        return slots;
    }

    // Detects tag-driven props/toys/accessories requested by the current scene node.
    static std::vector<ScenePropKind> detectSceneTagProps(const SceneNode* node) {
        std::vector<ScenePropKind> out;
        if (!node) return out;
        auto addKind = [&](ScenePropKind k) {
            if (std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
        };

        std::string combined = strutil::toLower(node->id + " " + node->displayName);
        for (const std::string& t : node->tags) {
            combined += " ";
            combined += strutil::toLower(t);
        }
        for (const SceneActionRef& a : node->actions) {
            combined += " ";
            combined += strutil::toLower(a.type);
        }

        if (combined.find("dildo") != std::string::npos ||
            combined.find("vibrator") != std::string::npos ||
            combined.find("toy") != std::string::npos) {
            addKind(ScenePropKind::Toy);
        }
        if (combined.find("blindfold") != std::string::npos) {
            addKind(ScenePropKind::Blindfold);
        }
        if (combined.find("cuff") != std::string::npos ||
            combined.find("bound") != std::string::npos ||
            combined.find("bondage") != std::string::npos) {
            addKind(ScenePropKind::Handcuffs);
        }
        if (combined.find("smoke") != std::string::npos ||
            combined.find("cigarette") != std::string::npos) {
            addKind(ScenePropKind::Cigarette);
        }
        if (combined.find("drink") != std::string::npos ||
            combined.find("wine") != std::string::npos ||
            combined.find("champagne") != std::string::npos) {
            addKind(ScenePropKind::Drink);
        }
        return out;
    }

    // Loads optional custom model keys & bone offsets from <dataDir>/oequip_props.ini
    bool loadPropConfig(const std::string& filePath) {
        std::ifstream f(filePath);
        if (!f.is_open()) return false;

        std::string line;
        while (std::getline(f, line)) {
            std::string s = OStimConfig::trim(line);
            if (s.empty() || s[0] == ';' || s[0] == '#' || s[0] == '[') continue;
            const size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = strutil::toLower(OStimConfig::trim(s.substr(0, eq)));
            const std::string val = OStimConfig::trim(s.substr(eq + 1));

            // Format: id=hexModelKey|boneTag|offX|offY|offZ|rotX|rotY|rotZ
            std::vector<std::string> parts;
            std::stringstream ss(val);
            std::string tok;
            while (std::getline(ss, tok, '|')) parts.push_back(OStimConfig::trim(tok));
            if (parts.empty()) continue;

            for (auto& def : defs_) {
                if (def.id != key) continue;
                def.modelKey = std::strtoull(parts[0].c_str(), nullptr, 0);
                if (parts.size() >= 2) def.boneTag  = std::atoi(parts[1].c_str());
                if (parts.size() >= 5) {
                    def.offset.x = std::strtof(parts[2].c_str(), nullptr);
                    def.offset.y = std::strtof(parts[3].c_str(), nullptr);
                    def.offset.z = std::strtof(parts[4].c_str(), nullptr);
                }
                if (parts.size() >= 8) {
                    def.rotDeg.x = std::strtof(parts[5].c_str(), nullptr);
                    def.rotDeg.y = std::strtof(parts[6].c_str(), nullptr);
                    def.rotDeg.z = std::strtof(parts[7].c_str(), nullptr);
                }
                break;
            }
        }
        return true;
    }

    const std::vector<PropDefinition>& definitions() const { return defs_; }
    const std::vector<AttachedPropInstance>& activeProps() const { return activeProps_; }

    bool isStraponActiveForSlot(int slotIdx) const {
        if (slotIdx < 0 || slotIdx >= 8) return false;
        return straponActive_[slotIdx];
    }

    // Evaluates the active scene stage and updates auto-strapons + tag-driven props.
    void syncForSceneNode(const SceneNode* node,
                          const std::vector<Ped>& actorPeds,
                          const std::vector<bool>& actorIsFemale,
                          bool enableAutoStrapon,
                          bool enableSceneProps,
                          const std::function<void(Ped, bool)>& onSetSkeletonStrapon) {
        clearAutoPropsOnly(onSetSkeletonStrapon);
        if (!node || actorPeds.empty()) return;

        // 1. Auto-strapon for F+F / pegging
        if (enableAutoStrapon) {
            const std::vector<int> wantSlots = detectStraponSlots(node, actorIsFemale);
            for (int slot : wantSlots) {
                if (slot >= 0 && slot < static_cast<int>(actorPeds.size()) && slot < 8) {
                    equipStraponInternal(actorPeds[static_cast<size_t>(slot)], slot, false, onSetSkeletonStrapon);
                }
            }
        }

        // 2. Tag-driven scene props
        if (enableSceneProps) {
            const std::vector<ScenePropKind> kinds = detectSceneTagProps(node);
            for (ScenePropKind k : kinds) {
                if (!actorPeds.empty()) {
                    equipProp(actorPeds[0], 0, k, false, onSetSkeletonStrapon);
                }
            }
        }
    }

    // Manual toggle from Living World UI (persists across stage changes until scene end or toggled off)
    bool toggleManualStrapon(Ped actor,
                             int actorSlot,
                             const std::function<void(Ped, bool)>& onSetSkeletonStrapon) {
        if (actorSlot < 0 || actorSlot >= 8) return false;
        if (straponActive_[actorSlot]) {
            removeProp(actor, ScenePropKind::Strapon, onSetSkeletonStrapon);
            manualStrapon_[actorSlot] = false;
            return false;
        }
        manualStrapon_[actorSlot] = true;
        equipStraponInternal(actor, actorSlot, true, onSetSkeletonStrapon);
        return true;
    }

    bool equipProp(Ped actor,
                   int actorSlot,
                   ScenePropKind kind,
                   bool manualOverride,
                   const std::function<void(Ped, bool)>& onSetSkeletonStrapon) {
        if (kind == ScenePropKind::Strapon) {
            return equipStraponInternal(actor, actorSlot, manualOverride, onSetSkeletonStrapon);
        }
        // Avoid duplicating same prop on same actor
        for (const auto& inst : activeProps_) {
            if (inst.actor == actor && inst.kind == kind) return true;
        }
        const PropDefinition* def = findDef(kind);
        if (!def) return false;

        AttachedPropInstance inst{};
        inst.actor          = actor;
        inst.actorSlot      = actorSlot;
        inst.kind           = kind;
        inst.id             = def->id;
        inst.manualOverride = manualOverride;
        inst.object         = trySpawnAndAttachObject(actor, *def);
        activeProps_.push_back(std::move(inst));
        return true;
    }

    void removeProp(Ped actor,
                    ScenePropKind kind,
                    const std::function<void(Ped, bool)>& onSetSkeletonStrapon) {
        for (size_t i = 0; i < activeProps_.size(); ) {
            if (activeProps_[i].actor == actor && activeProps_[i].kind == kind) {
                destroyPropObject(activeProps_[i].object);
                if (kind == ScenePropKind::Strapon) {
                    if (activeProps_[i].actorSlot >= 0 && activeProps_[i].actorSlot < 8) {
                        straponActive_[activeProps_[i].actorSlot] = false;
                    }
                    if (onSetSkeletonStrapon) onSetSkeletonStrapon(actor, false);
                }
                activeProps_.erase(activeProps_.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }

    void clearAll(const std::function<void(Ped, bool)>& onSetSkeletonStrapon) {
        for (const auto& inst : activeProps_) {
            destroyPropObject(inst.object);
            if (inst.kind == ScenePropKind::Strapon && onSetSkeletonStrapon) {
                onSetSkeletonStrapon(inst.actor, false);
            }
        }
        activeProps_.clear();
        for (int i = 0; i < 8; ++i) {
            straponActive_[i] = false;
            manualStrapon_[i] = false;
        }
    }

    std::string buildEquippedSummary() const {
        if (activeProps_.empty()) return "None";
        std::string s;
        for (size_t i = 0; i < activeProps_.size(); ++i) {
            if (i > 0) s += ", ";
            s += activeProps_[i].id;
            char buf[16];
            std::snprintf(buf, sizeof(buf), " (A%d)", activeProps_[i].actorSlot + 1);
            s += buf;
        }
        return s;
    }

private:
    void initBuiltInDefs() {
        defs_.clear();
        defs_.push_back(PropDefinition{ScenePropKind::Strapon,   "strapon",   "Strapon",   0ULL, 11816, {0.0f, 0.10f, -0.02f}, {0.0f, 0.0f, 0.0f}});
        defs_.push_back(PropDefinition{ScenePropKind::Toy,       "toy",       "Toy",       0ULL, 57005, {0.06f, 0.02f, -0.02f}, {0.0f, 90.0f, 0.0f}});
        defs_.push_back(PropDefinition{ScenePropKind::Blindfold, "blindfold", "Blindfold", 0ULL, 31086, {0.02f, 0.06f, 0.03f}, {0.0f, 0.0f, 0.0f}});
        defs_.push_back(PropDefinition{ScenePropKind::Handcuffs, "handcuffs", "Handcuffs", 0ULL, 18905, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}});
        defs_.push_back(PropDefinition{ScenePropKind::Cigarette, "cigarette", "Cigarette", 0ULL, 57005, {0.09f, 0.03f, 0.0f}, {0.0f, 0.0f, 0.0f}});
        defs_.push_back(PropDefinition{ScenePropKind::Drink,     "drink",     "Drink",     0ULL, 57005, {0.08f, 0.02f, -0.04f}, {0.0f, 0.0f, 0.0f}});
    }

    const PropDefinition* findDef(ScenePropKind k) const {
        for (const auto& d : defs_) {
            if (d.kind == k) return &d;
        }
        return nullptr;
    }

    bool equipStraponInternal(Ped actor,
                              int actorSlot,
                              bool manualOverride,
                              const std::function<void(Ped, bool)>& onSetSkeletonStrapon) {
        if (actorSlot < 0 || actorSlot >= 8) return false;
        straponActive_[actorSlot] = true;
        if (onSetSkeletonStrapon) onSetSkeletonStrapon(actor, true);

        for (auto& inst : activeProps_) {
            if (inst.actor == actor && inst.kind == ScenePropKind::Strapon) {
                if (manualOverride) inst.manualOverride = true;
                return true;
            }
        }
        const PropDefinition* def = findDef(ScenePropKind::Strapon);
        AttachedPropInstance inst{};
        inst.actor          = actor;
        inst.actorSlot      = actorSlot;
        inst.kind           = ScenePropKind::Strapon;
        inst.id             = "strapon";
        inst.manualOverride = manualOverride;
        if (def) inst.object = trySpawnAndAttachObject(actor, *def);
        activeProps_.push_back(std::move(inst));
        return true;
    }

    void clearAutoPropsOnly(const std::function<void(Ped, bool)>& onSetSkeletonStrapon) {
        for (size_t i = 0; i < activeProps_.size(); ) {
            if (!activeProps_[i].manualOverride) {
                destroyPropObject(activeProps_[i].object);
                if (activeProps_[i].kind == ScenePropKind::Strapon) {
                    const int slot = activeProps_[i].actorSlot;
                    if (slot >= 0 && slot < 8 && !manualStrapon_[slot]) {
                        straponActive_[slot] = false;
                        if (onSetSkeletonStrapon) onSetSkeletonStrapon(activeProps_[i].actor, false);
                    }
                }
                activeProps_.erase(activeProps_.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }

    static Object trySpawnAndAttachObject(Ped actor, const PropDefinition& def) {
        if (def.modelKey == 0 || !nat::doesEntityExist(actor)) return Object{};
        const Vector3 pos = nat::getEntityCoords(actor);
        Object obj{};
        if (!spawnObject(def.modelKey, pos, &obj) || !obj.valid()) {
            return Object{};
        }
        nat::setEntityCollision(obj, false, false);
        if (nativeExists(nid::ATTACH_ENTITY_TO_ENTITY)) {
            int boneIdx = 0;
            if (nativeExists(nid::GET_PED_BONE_INDEX)) {
                boneIdx = nat::getPedBoneIndex(actor, def.boneTag);
            }
            nat::attachEntityToEntity(obj, actor, boneIdx,
                                      def.offset, def.rotDeg,
                                      false, false, false, 2, true);
        }
        return obj;
    }

    static void destroyPropObject(Object obj) {
        if (!obj.valid() || !nat::doesEntityExist(obj)) return;
        nat::detachEntity(obj, false, false);
        nat::deleteObject(&obj);
    }

    std::vector<PropDefinition>       defs_;
    std::vector<AttachedPropInstance> activeProps_;
    bool                              straponActive_[8]{};
    bool                              manualStrapon_[8]{};
};

}  // namespace ostim
