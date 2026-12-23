// src/ostim_furniture.h — Synchronous LOS raycast furniture scanner & bounding-box classifier.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "natives.h"

namespace ostim {

struct FurnitureSpot {
    std::string type;              // "none", "bed", "bench", "chair", "table", "wall", "car_hood", "car_trunk", "car_backseat", "car_interior"
    std::string label;             // e.g. "Current Ground", "Bed (1.8m)", "Car Hood (2.1m)"
    Entity      entity{};
    Vector3     pos{};
    float       headingRad = 0.0f;
    float       surfaceZ   = 0.0f;
    float       dist       = 0.0f;
    bool        valid      = false;
    bool        isVehicle  = false;
    uint8_t     vehicleZone = 0;   // 0=none, 1=hood, 2=trunk, 3=backseat, 4=interior
};

class FurnitureScanner {
public:
    static constexpr float kPi       = 3.14159265358979323846f;
    static constexpr float kDegToRad = kPi / 180.0f;

    static float wrapAngleRad(float a) {
        while (a > kPi)  a -= 2.0f * kPi;
        while (a < -kPi) a += 2.0f * kPi;
        return a;
    }

    // Pure-math helper: derives 4 usable OStim zones from a vehicle's world position, heading (radians),
    // and model bounding box [lo, hi]. Safe to unit-test offline without game natives.
    static std::vector<FurnitureSpot> computeVehicleSpots(Entity veh,
                                                          const Vector3& entPos,
                                                          float entHeadingRad,
                                                          const Vector3& lo,
                                                          const Vector3& hi,
                                                          float distFromPlayer) {
        std::vector<FurnitureSpot> out;
        const float width  = std::fabs(hi.x - lo.x);
        const float length = std::fabs(hi.y - lo.y);
        const float height = std::fabs(hi.z - lo.z);
        if (length < 1.8f || width < 0.7f || height < 0.6f) return out;

        // GTA heading convention: forward = (-sin(h), cos(h)), right = (cos(h), sin(h))
        const float fwdX = -std::sin(entHeadingRad);
        const float fwdY =  std::cos(entHeadingRad);
        const float rgtX =  std::cos(entHeadingRad);
        const float rgtY =  std::sin(entHeadingRad);

        auto toWorld = [&](float localX, float localY, float worldZ) -> Vector3 {
            return {
                entPos.x + rgtX * localX + fwdX * localY,
                entPos.y + rgtY * localX + fwdY * localY,
                worldZ
            };
        };

        const float baseZ     = entPos.z + lo.z;
        const float hoodZ     = baseZ + std::clamp(height * 0.56f, 0.75f, 1.32f);
        const float trunkZ    = baseZ + std::clamp(height * 0.58f, 0.78f, 1.38f);
        const float seatZ     = baseZ + std::clamp(height * 0.36f, 0.44f, 0.88f);
        const float cabinZ    = baseZ + std::clamp(height * 0.34f, 0.42f, 0.84f);

        const float hoodY     = lo.y + length * 0.78f;   // front hood deck
        const float trunkY    = lo.y + length * 0.16f;   // rear trunk deck
        const float backSeatY = lo.y + length * 0.36f;   // rear bench / back seat
        const float cabinY    = lo.y + length * 0.52f;   // center cabin / passenger side

        auto pushZone = [&](const char* type, const char* pretty, uint8_t zoneId,
                            float lx, float ly, float z, float hdgRad) {
            char labelBuf[72];
            std::snprintf(labelBuf, sizeof(labelBuf), "%s (%.1fm)", pretty, distFromPlayer);
            FurnitureSpot s{};
            s.type        = type;
            s.label       = labelBuf;
            s.entity      = veh;
            s.pos         = toWorld(lx, ly, z);
            s.headingRad  = wrapAngleRad(hdgRad);
            s.surfaceZ    = z;
            s.dist        = distFromPlayer;
            s.valid       = true;
            s.isVehicle   = true;
            s.vehicleZone = zoneId;
            out.push_back(std::move(s));
        };

        // 1. Car Hood (table/bench-like surface, facing front)
        pushZone("car_hood", "Car Hood", 1, 0.0f, hoodY, hoodZ, entHeadingRad);
        // 2. Car Trunk (table/bench-like surface, facing rear)
        pushZone("car_trunk", "Car Trunk", 2, 0.0f, trunkY, trunkZ, entHeadingRad + kPi);
        // 3. Car Back Seat (bed/bench-like interior)
        pushZone("car_backseat", "Car Back Seat", 3, 0.0f, backSeatY, seatZ, entHeadingRad + kPi * 0.5f);
        // 4. Car Cabin Interior (chair/bench-like interior)
        pushZone("car_interior", "Car Cabin", 4, width * 0.14f, cabinY, cabinZ, entHeadingRad);

        return out;
    }

    // Scans around playerPed using a multi-angle horizontal + downward fan of synchronous LOS probes.
    // Must be called from a ViceHook script fiber.
    static std::vector<FurnitureSpot> scanNearby(Ped playerPed, float radius = 6.0f) {
        std::vector<FurnitureSpot> results;
        if (!nat::doesEntityExist(playerPed)) return results;

        radius = std::clamp(radius, 1.5f, 15.0f);
        const Vector3 pPos       = nat::getEntityCoords(playerPed);
        const float   pHeading   = nat::getEntityHeading(playerPed);
        float         groundZ    = pPos.z - 0.95f;
        nat::getGroundZAndNormal({pPos.x, pPos.y, pPos.z + 0.5f}, groundZ);

        // Always include Current Ground ("none") as entry 0
        // Note: GET_ENTITY_HEADING returns RADIANS in GTA VI 1.0.2.1.
        FurnitureSpot groundSpot{};
        groundSpot.type       = "none";
        groundSpot.label      = "Current Ground";
        groundSpot.pos        = {pPos.x, pPos.y, groundZ};
        groundSpot.headingRad = pHeading;
        groundSpot.surfaceZ   = groundZ;
        groundSpot.dist       = 0.0f;
        groundSpot.valid      = true;
        results.push_back(groundSpot);

        struct HitRecord {
            Entity  entity{};
            Vector3 hitPos{};
            Vector3 normal{};
            float   dist = 0.0f;
            bool    knownVehicle = false;
        };

        std::vector<HitRecord> uniqueEntityHits;
        bool        hasStaticWall  = false;
        Vector3     bestWallPos{};
        Vector3     bestWallNorm{};
        float       bestWallDist   = radius + 1.0f;

        auto dist2D = [](const Vector3& a, const Vector3& b) -> float {
            const float dx = a.x - b.x;
            const float dy = a.y - b.y;
            return std::sqrt(dx * dx + dy * dy);
        };

        auto addUniqueEntity = [&](Entity ent, const Vector3& hitPos, const Vector3& normal, float d, bool knownVeh) {
            if (!ent.valid() || ent == playerPed || nat::isEntityAPed(ent)) return;
            for (auto& rec : uniqueEntityHits) {
                if (rec.entity == ent) {
                    if (knownVeh) rec.knownVehicle = true;
                    return;
                }
            }
            uniqueEntityHits.push_back(HitRecord{ent, hitPos, normal, d, knownVeh});
        };

        // 0. Check player's current or last vehicle directly (even if player is seated inside it)
        const Entity playerVeh = nat::getVehiclePedIsIn(playerPed, true);
        if (playerVeh.valid() && nat::doesEntityExist(playerVeh)) {
            const Vector3 vPos = nat::getEntityCoords(playerVeh);
            const float   vd   = dist2D(pPos, vPos);
            if (vd <= radius + 3.0f) {
                addUniqueEntity(playerVeh, vPos, {0.0f, 0.0f, 1.0f}, vd, true);
            }
        }

        auto recordProbe = [&](const Vector3& from, const Vector3& to, int flags) {
            const int handle = nat::startSyncLosProbe(from, to, flags, playerPed, 7);
            if (handle == 0) return;
            bool    hit = false;
            Vector3 endPos{};
            Vector3 normal{};
            Entity  hitEnt{};
            nat::getShapeTestResult(handle, hit, endPos, normal, hitEnt, false);
            if (!hit || !std::isfinite(endPos.x + endPos.y + endPos.z)) return;

            const float d = dist2D(pPos, endPos);
            if (d > radius + 0.5f) return;

            if (hitEnt.valid()) {
                addUniqueEntity(hitEnt, endPos, normal, d, false);
            } else {
                // Static world geometry: check for vertical wall surface
                const float nLen = std::sqrt(normal.x * normal.x + normal.y * normal.y + normal.z * normal.z);
                if (nLen > 0.5f && std::fabs(normal.z / nLen) < 0.25f &&
                    endPos.z >= groundZ + 0.45f && endPos.z <= groundZ + 2.1f) {
                    if (d < bestWallDist && d >= 0.35f) {
                        bestWallDist = d;
                        bestWallPos  = endPos;
                        bestWallNorm = {normal.x / nLen, normal.y / nLen, normal.z / nLen};
                        hasStaticWall = true;
                    }
                }
            }
        };

        // Flags: 1 = world geometry, 2 = vehicles, 16 = objects/props
        constexpr int kFlagsWorldVehProps = 1 | 2 | 16;

        // 1. Horizontal fan: 16 azimuth directions x 2 heights (low + torso)
        constexpr int   kHorizRays = 16;
        const     float heights[2] = {groundZ + 0.42f, groundZ + 1.05f};
        for (int h = 0; h < 2; ++h) {
            const Vector3 from{pPos.x, pPos.y, heights[h]};
            for (int i = 0; i < kHorizRays; ++i) {
                const float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kHorizRays);
                const Vector3 to{
                    pPos.x + std::cos(ang) * radius,
                    pPos.y + std::sin(ang) * radius,
                    heights[h]
                };
                recordProbe(from, to, kFlagsWorldVehProps);
            }
        }

        // 2. Downward ring probes to catch low beds, benches, tables, and vehicles
        constexpr int   kDownRays = 12;
        const     float rings[2]  = {std::min(2.0f, radius * 0.45f), std::min(4.2f, radius * 0.85f)};
        for (float r : rings) {
            for (int i = 0; i < kDownRays; ++i) {
                const float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kDownRays);
                const float x   = pPos.x + std::cos(ang) * r;
                const float y   = pPos.y + std::sin(ang) * r;
                recordProbe({x, y, groundZ + 1.65f}, {x, y, groundZ - 0.5f}, 2 | 16);
            }
        }

        // 3. Classify each unique hit entity via GET_MODEL_DIMENSIONS + vehicle detection
        std::vector<FurnitureSpot> candidates;
        int vehiclesEmitted = 0;
        for (const HitRecord& rec : uniqueEntityHits) {
            if (!nat::doesEntityExist(rec.entity)) continue;
            const uint64_t modelKey = nat::getEntityModel(rec.entity);
            if (!modelKey) continue;

            Vector3 lo{}, hi{};
            if (!nat::getModelDimensions(modelKey, lo, hi)) continue;

            const float width    = std::fabs(hi.x - lo.x);
            const float depth    = std::fabs(hi.y - lo.y);
            const float height   = std::fabs(hi.z - lo.z);
            const float maxHoriz = std::max(width, depth);
            const float minHoriz = std::min(width, depth);

            const Vector3 entPos  = nat::getEntityCoords(rec.entity);
            const float   entHdg  = nat::getEntityHeading(rec.entity);
            const float   entDist = dist2D(pPos, entPos);
            if (entDist > radius + 3.0f) continue;

            bool isVeh = rec.knownVehicle || nat::isEntityAVehicle(rec.entity);
            if (!isVeh && !nativeExists(nid::IS_ENTITY_A_VEHICLE) &&
                !nat::isEntityAnObject(rec.entity)) {
                // Safe bbox heuristic when IS_ENTITY_A_VEHICLE is unavailable
                if (depth >= 2.8f && depth <= 7.2f && width >= 1.35f && width <= 2.9f &&
                    height >= 1.05f && height <= 2.65f) {
                    isVeh = true;
                }
            }

            if (isVeh) {
                if (vehiclesEmitted < 2) {
                    auto vSpots = computeVehicleSpots(rec.entity, entPos, entHdg, lo, hi, entDist);
                    for (auto& vs : vSpots) {
                        candidates.push_back(std::move(vs));
                    }
                    ++vehiclesEmitted;
                }
                continue;
            }

            // Ignore tiny clutter or giant building meshes
            if (maxHoriz < 0.35f || maxHoriz > 5.0f || height < 0.22f || height > 3.6f) continue;
            if (entDist > radius + 1.5f) continue;

            std::string fType;
            std::string pretty;
            float       surfZ = entPos.z + hi.z;

            if (maxHoriz >= 1.65f && minHoriz >= 0.85f && height >= 0.30f && height <= 1.50f) {
                fType  = "bed";
                pretty = "Bed";
                surfZ  = entPos.z + lo.z + std::min(height * 0.65f, 0.68f);
            } else if (maxHoriz >= 1.15f && minHoriz >= 0.35f && minHoriz < 0.95f &&
                       height >= 0.35f && height <= 1.25f) {
                fType  = "bench";
                pretty = "Bench";
                surfZ  = entPos.z + lo.z + std::min(height * 0.52f, 0.52f);
            } else if (maxHoriz >= 0.72f && minHoriz >= 0.45f &&
                       height >= 0.62f && height <= 1.25f) {
                fType  = "table";
                pretty = "Table";
                surfZ  = entPos.z + hi.z;
            } else if (maxHoriz >= 0.38f && maxHoriz <= 1.15f && minHoriz >= 0.35f &&
                       height >= 0.40f && height <= 1.35f) {
                fType  = "chair";
                pretty = "Chair";
                surfZ  = entPos.z + lo.z + std::min(height * 0.48f, 0.52f);
            } else if (height >= 1.65f && minHoriz <= 0.60f && maxHoriz >= 0.75f) {
                fType  = "wall";
                pretty = "Wall";
                surfZ  = groundZ;
            } else {
                continue;
            }

            char labelBuf[64];
            std::snprintf(labelBuf, sizeof(labelBuf), "%s (%.1fm)", pretty.c_str(), entDist);

            FurnitureSpot spot{};
            spot.type       = std::move(fType);
            spot.label      = labelBuf;
            spot.entity     = rec.entity;
            spot.pos        = {entPos.x, entPos.y, surfZ};
            spot.headingRad = entHdg;
            spot.surfaceZ   = surfZ;
            spot.dist       = entDist;
            spot.valid      = true;
            candidates.push_back(std::move(spot));
        }

        // 4. Add closest static world wall if discovered
        if (hasStaticWall) {
            // Stand 0.35m in front of the wall, facing away from wall along its outward normal
            const Vector3 wallAnchor{
                bestWallPos.x + bestWallNorm.x * 0.35f,
                bestWallPos.y + bestWallNorm.y * 0.35f,
                groundZ
            };
            // GTA heading: forward = (-sin(rad), cos(rad)) => rad = atan2(-nx, ny)
            const float wallHeadingRad = std::atan2(-bestWallNorm.x, bestWallNorm.y);

            char labelBuf[64];
            std::snprintf(labelBuf, sizeof(labelBuf), "Wall (%.1fm)", bestWallDist);

            FurnitureSpot spot{};
            spot.type       = "wall";
            spot.label      = labelBuf;
            spot.pos        = wallAnchor;
            spot.headingRad = wallHeadingRad;
            spot.surfaceZ   = groundZ;
            spot.dist       = bestWallDist;
            spot.valid      = true;
            candidates.push_back(std::move(spot));
        }

        std::sort(candidates.begin(), candidates.end(),
                  [](const FurnitureSpot& a, const FurnitureSpot& b) {
                      if (std::fabs(a.dist - b.dist) > 0.05f) return a.dist < b.dist;
                      return a.vehicleZone < b.vehicleZone;
                  });

        constexpr size_t kMaxReturnedSpots = 20;
        for (size_t i = 0; i < candidates.size() && results.size() < kMaxReturnedSpots; ++i) {
            results.push_back(std::move(candidates[i]));
        }
        return results;
    }
};

// ============================================================================
//  VehicleSuspensionDriver — Rhythmic suspension rocking synced to scene speed
// ============================================================================
struct VehicleRockImpulse {
    float forceZ   = 0.0f;   // vertical bounce force
    float forceLat = 0.0f;   // subtle lateral sway
    float offsetX  = 0.0f;   // offset from center of mass for roll torque
    float offsetY  = 0.0f;   // offset from center of mass for pitch torque
    float rollDeg  = 0.0f;   // fallback visual roll angle (deg) when force native absent
    float pitchDeg = 0.0f;   // fallback visual pitch angle (deg)
};

class VehicleSuspensionDriver {
public:
    static constexpr float kTwoPi = 6.28318530717958647692f;

    // Pure math impulse computation synced to scene phase, speed, climax, and zone.
    static VehicleRockImpulse computeRockingImpulse(float phaseSec,
                                                    float speed,
                                                    bool climaxing,
                                                    float strength,
                                                    uint8_t vehicleZone = 0) {
        VehicleRockImpulse imp{};
        const float st = std::clamp(strength, 0.0f, 2.0f);
        if (st <= 0.001f) return imp;

        const float clampedSpeed = std::clamp(speed, 0.3f, 3.5f);
        const float freqHz       = 0.85f + clampedSpeed * 0.95f + (climaxing ? 0.85f : 0.0f);
        const float theta        = phaseSec * kTwoPi * freqHz;
        const float wave         = std::sin(theta);
        const float sway         = std::sin(theta * 0.5f + 0.7f);
        const float amp          = st * (climaxing ? 1.55f : 1.0f) * (0.65f + 0.35f * clampedSpeed);

        imp.forceZ   = wave * 1.15f * amp;
        imp.forceLat = sway * 0.28f * amp;
        imp.offsetX  = 0.35f * sway;
        if (vehicleZone == 1) {
            imp.offsetY = 1.15f;   // hood: nose pitches down/up
        } else if (vehicleZone == 2) {
            imp.offsetY = -1.15f;  // trunk: rear pitches down/up
        } else {
            imp.offsetY = -0.25f;  // cabin / backseat: balanced roll + rear pitch
        }
        imp.rollDeg  = sway * 1.45f * amp;
        imp.pitchDeg = wave * 1.15f * amp;
        return imp;
    }

    void tick(Entity vehicle,
              float dtSec,
              float phaseSec,
              float speed,
              bool climaxing,
              float strength,
              uint8_t vehicleZone) {
        if (!vehicle.valid() || !nat::doesEntityExist(vehicle) || strength <= 0.01f) {
            reset();
            return;
        }
        dtSec = std::clamp(dtSec, 0.0f, 0.1f);
        accumSec_ += dtSec;
        if (accumSec_ < 0.033f) return;  // ~30 Hz physics impulse cadence
        accumSec_ = 0.0f;

        const VehicleRockImpulse imp =
            computeRockingImpulse(phaseSec, speed, climaxing, strength, vehicleZone);

        if (nativeExists(nid::APPLY_FORCE_TO_ENTITY)) {
            nat::applyForceToEntity(vehicle, 1,
                                    Vector3{imp.forceLat, 0.0f, imp.forceZ},
                                    Vector3{imp.offsetX, imp.offsetY, 0.15f},
                                    0, true, false, true, false, true);
            activeVehicle_ = vehicle;
            usedRotFallback_ = false;
        } else {
            // Graceful fallback when APPLY_FORCE_TO_ENTITY is unavailable: tiny reversible rotation oscillation
            if (activeVehicle_ != vehicle || !hasBaseHeading_) {
                activeVehicle_   = vehicle;
                baseHeadingDeg_  = nat::getEntityHeading(vehicle) * (180.0f / 3.14159265358979323846f);
                hasBaseHeading_  = true;
            }
            nat::setEntityRotation(vehicle, Vector3{imp.pitchDeg, imp.rollDeg, baseHeadingDeg_}, 2, true);
            usedRotFallback_ = true;
        }
    }

    void reset() {
        if (usedRotFallback_ && activeVehicle_.valid() && nat::doesEntityExist(activeVehicle_) && hasBaseHeading_) {
            nat::setEntityRotation(activeVehicle_, Vector3{0.0f, 0.0f, baseHeadingDeg_}, 2, true);
        }
        activeVehicle_   = Entity{};
        hasBaseHeading_  = false;
        usedRotFallback_ = false;
        accumSec_        = 0.0f;
    }

private:
    Entity activeVehicle_{};
    float  baseHeadingDeg_  = 0.0f;
    bool   hasBaseHeading_  = false;
    bool   usedRotFallback_ = false;
    float  accumSec_        = 0.0f;
};

}  // namespace ostim
