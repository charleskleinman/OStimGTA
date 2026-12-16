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
    std::string type;              // "none", "bed", "bench", "chair", "table", "wall"
    std::string label;             // e.g. "Current Ground", "Bed (1.8m)"
    Entity      entity{};
    Vector3     pos{};
    float       headingRad = 0.0f;
    float       surfaceZ   = 0.0f;
    float       dist       = 0.0f;
    bool        valid      = false;
};

class FurnitureScanner {
public:
    static constexpr float kPi       = 3.14159265358979323846f;
    static constexpr float kDegToRad = kPi / 180.0f;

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
                if (hitEnt == playerPed || nat::isEntityAPed(hitEnt)) return;
                for (const auto& rec : uniqueEntityHits) {
                    if (rec.entity == hitEnt) return;
                }
                uniqueEntityHits.push_back(HitRecord{hitEnt, endPos, normal, d});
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

        // Flags: 1 = world geometry, 16 = objects/props
        constexpr int kFlagsWorldAndProps = 1 | 16;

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
                recordProbe(from, to, kFlagsWorldAndProps);
            }
        }

        // 2. Downward ring probes to catch low beds, benches, and tables
        constexpr int   kDownRays = 12;
        const     float rings[2]  = {std::min(2.0f, radius * 0.45f), std::min(4.2f, radius * 0.85f)};
        for (float r : rings) {
            for (int i = 0; i < kDownRays; ++i) {
                const float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kDownRays);
                const float x   = pPos.x + std::cos(ang) * r;
                const float y   = pPos.y + std::sin(ang) * r;
                recordProbe({x, y, groundZ + 1.65f}, {x, y, groundZ - 0.5f}, 16);
            }
        }

        // 3. Classify each unique hit entity via GET_MODEL_DIMENSIONS
        std::vector<FurnitureSpot> candidates;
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

            // Ignore tiny clutter or giant building meshes
            if (maxHoriz < 0.35f || maxHoriz > 5.0f || height < 0.22f || height > 3.6f) continue;

            const Vector3 entPos = nat::getEntityCoords(rec.entity);
            const float   entHdg = nat::getEntityHeading(rec.entity);
            const float   entDist = dist2D(pPos, entPos);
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
                      return a.dist < b.dist;
                  });

        constexpr size_t kMaxReturnedSpots = 16;
        for (size_t i = 0; i < candidates.size() && results.size() < kMaxReturnedSpots; ++i) {
            results.push_back(std::move(candidates[i]));
        }
        return results;
    }
};

}  // namespace ostim
