// src/external_api_engine.inc - External integration API, engine half. Included once by OStimGTA.cpp inside its
// anonymous namespace, after the scene start / stop helpers. Everything here runs on the scriptMain fiber.
//
// Scene changes are found by comparing each scene with the previous frame, so scenes started from the menu,
// hotkeys, Auto-Mode, ONights or another plugin are all reported the same way.

namespace extapi_engine {

using extapi::Obj;
using extapi::quote;

constexpr int       kGroups           = 1 + MultiThreadManager::kMaxBgThreads;  // 0 = the player's scene
constexpr float     kMaxStartDistance = 15.0f;  // participants further apart would be teleported to each other
constexpr float     kObserverRadius   = 30.0f;
constexpr ULONGLONG kStateEveryMs     = 250ULL;
constexpr ULONGLONG kObserversEveryMs = 1000ULL;

// Verified against vi-natives; both are optional (nativeExists).
constexpr uint64_t kNidLosEntity = 0xD2DC5E5303200848ull;  // HAS_ENTITY_CLEAR_LOS_TO_ENTITY
constexpr uint64_t kNidRoomKey   = 0x14AD5039F891B91Full;  // GET_ROOM_KEY_FROM_ENTITY

// What a participant is going through, reduced to what's worth an event.
struct Feel {
    int  stage     = 0;      // 0 calm, 1 warming, 2 building, 3 close (index into kStages)
    int  climaxes  = 0;
    bool climaxing = false;
    bool afterglow = false;
    bool tired     = false;
};
constexpr const char* kStages[]    = {"calm", "warming", "building", "close"};
constexpr float       kStageAt[]   = {0.0f, 25.0f, 55.0f, 80.0f};
constexpr float       kStageSlack  = 8.0f;   // has to fall this far below a threshold before the stage drops again

struct Track {
    bool              active = false;
    std::string       id;
    std::string       origin;
    const SceneNode*  node        = nullptr;
    bool              paused      = false;
    bool              autoMode    = false;
    bool              aftercare   = false;
    float             elapsed     = 0.0f;
    std::vector<Ped>  peds;
    std::vector<bool> undressed;
    std::vector<Feel> feel;                 // one per participant, as last reported
    int               speed       = 0;
    std::string       furnType;
    Entity            furnEntity{};
    Vector3           anchor{};
    ULONGLONG         stateMs     = 0;
    ULONGLONG         observersMs = 0;
    std::string       observers   = "[]";
};

static Track        g_tracks[kGroups];
static uint64_t     g_serial    = 0;
static ULONGLONG    g_bootTag   = 0;
static std::string  g_nextOrigin[kGroups];       // set by an API start, used by the scene it creates
static std::string  g_endReason[kGroups];        // set by an API stop
static bool         g_navByApi[kGroups] = {};
static bool         g_pausedByApi       = false;
static SocialStatusSnapshot g_lastSocial{};

static OStimThread& threadOf(int group) { return group == 0 ? g_thread : g_multiThread.externalThread(group - 1); }

static std::string hexOf(const Entity& e) { return extapi::entityHex(e.a, e.b); }

static int groupOf(const std::string& id) {
    for (int i = 0; i < kGroups; ++i) if (g_tracks[i].active && g_tracks[i].id == id) return i;
    return -1;
}

static uint32_t roomKey(Entity e) {
    return nativeExists(kNidRoomKey) ? static_cast<uint32_t>(vh::invoke<uint32_t>(kNidRoomKey, e)) : 0u;
}

static std::string categoriesOf(const SceneNode& n) {
    const uint32_t m = classifySceneCategories(n);
    const auto has   = [m](ui::SceneCategory c) { return (m & (1u << static_cast<uint8_t>(c))) != 0u; };
    std::vector<std::string> out;
    if (has(ui::SceneCategory::IDLE))     out.push_back("\"idle\"");
    if (has(ui::SceneCategory::FOREPLAY)) out.push_back("\"affection\"");
    if (g_graph.isNodeSexual(n))          out.push_back("\"intimate\"");
    if (has(ui::SceneCategory::SOLO))     out.push_back("\"solo\"");
    if (!n.furnitureType.empty())         out.push_back("\"furniture\"");
    return extapi::arrayOf(out);
}

static bool isVehicleFurniture(const std::string& t) { return t.rfind("car_", 0) == 0; }

static std::string nameOf(const SceneNode* n) { return !n ? "" : (n->displayName.empty() ? n->id : n->displayName); }

static std::string animationJson(const SceneNode* n) {
    if (!n) return "null";
    return Obj().str("id", n->id).str("name", nameOf(n)).raw("categories", categoriesOf(*n))
        .boolean("intimate", g_graph.isNodeSexual(*n)).boolean("isTransition", n->isTransition).done();
}

static int stageOf(float excitement, int before) {
    int st = 0;
    for (int i = 1; i < 4; ++i) {
        if (excitement >= kStageAt[i] - (before >= i ? kStageSlack : 0.0f)) st = i;
    }
    return st;
}

static std::string participantsJson(const OStimThread& th) {
    std::vector<std::string> out;
    int slot = 0;
    for (const auto& a : th.actors()) {
        out.push_back(Obj().integer("slot", slot++).str("entity", hexOf(a.ped)).boolean("isPlayer", a.isPlayer)
                          .boolean("isFemale", a.isFemale).str("name", a.name)
                          .str("model", nat::doesEntityExist(a.ped) ? extapi::entityHex(0, nat::getEntityModel(a.ped)).substr(16) : "")
                          .boolean("spawnedByOStim", a.spawnedByOStim).boolean("undressed", a.undressed)
                          .number("excitement", a.excitement).str("stage", kStages[stageOf(a.excitement, 0)])
                          .boolean("climaxing", a.isClimaxing).integer("climaxCount", a.climaxCount)
                          .boolean("afterglow", a.isAfterglow).number("stamina", a.stamina).done());
    }
    return extapi::arrayOf(out);
}

static std::string transitionsJson(const OStimThread& th) {
    std::vector<std::string> out;
    if (const SceneNode* src = th.navigationSourceNode(); src && !th.isInAftercareMode()) {
        for (const NavOption& nav : src->navigations) {
            const SceneNode* d = g_graph.findNode(nav.destination);
            if (!d || !d->hasAnimation || d->actorCount() != th.actorCount()) continue;
            out.push_back(Obj().str("id", d->id).str("name", nameOf(d)).raw("categories", categoriesOf(*d))
                              .boolean("intimate", g_graph.isNodeSexual(*d)).done());
        }
    }
    return extapi::arrayOf(out);
}

static std::string locationJson(const OStimThread& th) {
    const Ped lead    = th.actors().empty() ? Ped{} : th.actors()[0].ped;
    const int inter   = nat::getInteriorFromEntity(lead);
    const auto& f     = th.furniture();
    const Vector3 p   = th.anchorPos();
    return Obj().str("type", f.isVehicle ? "vehicle" : (inter != 0 ? "interior" : "exterior"))
        .integer("interior", inter).integer("room", roomKey(lead)).number("x", p.x).number("y", p.y).number("z", p.z)
        .str("furniture", f.type == "none" ? "" : f.type).boolean("vehicle", f.isVehicle)
        .str("furnitureEntity", f.entity.valid() ? hexOf(f.entity) : "").done();
}

static const char* stateName(int g, const OStimThread& th) {
    if (th.isInAftercareMode()) return "aftercare";
    if (th.isPaused()) return "paused";
    return (g_tracks[g].node && g_tracks[g].node->isTransition) ? "transitioning" : "active";
}

static std::string stateJson(int g) {
    const Track&       t  = g_tracks[g];
    const OStimThread& th = threadOf(g);
    bool player = false;
    for (const auto& a : th.actors()) player = player || a.isPlayer;
    return Obj().str("sceneId", t.id).integer("group", g).str("state", stateName(g, th)).str("origin", t.origin)
        .boolean("playerInvolved", player).raw("participants", participantsJson(th))
        .raw("animation", animationJson(t.node)).raw("location", locationJson(th))
        .integer("transitionCount", [&] {
            const SceneNode* s = th.navigationSourceNode();
            return s && !th.isInAftercareMode() ? static_cast<long long>(s->navigations.size()) : 0LL;
        }())
        .integer("speed", th.speedIndex()).integer("speedCount", th.speedCount())
        .boolean("autoMode", th.isAutoMode()).boolean("frozenByPhotoMode", g == 0 && g_photoMode.isFrozen())
        .number("elapsedSec", th.sceneElapsedSec()).done();
}

static std::string observersJson(int g, const OStimThread& th) {
    std::vector<std::string> out;
    if (th.actors().empty()) return "[]";
    const Ped     lead   = th.actors()[0].ped;
    const Vector3 center = th.anchorPos();
    const int     inter  = nat::getInteriorFromEntity(lead);
    const uint32_t room  = roomKey(lead);
    const bool    los    = nativeExists(kNidLosEntity);
    const Ped     player = nat::playerPedId();
    std::vector<Entity> found;
    nat::forEachNearbyPed(lead, [&](Entity e) { if (found.size() < 24) found.push_back(e); });
    bool havePlayer = false;
    for (const Entity& e : found) havePlayer = havePlayer || e == player;
    if (!havePlayer && nat::doesEntityExist(player)) found.push_back(player);
    for (const Entity& e : found) {
        bool inScene = g == 0 ? g_multiThread.isPedInAnyBgThread(e) : false;
        for (const auto& a : th.actors()) inScene = inScene || a.ped == e;
        if (g != 0 && g_thread.isActive()) for (const auto& a : g_thread.actors()) inScene = inScene || a.ped == e;
        if (inScene || !nat::isEntityVisible(e) || !safety::isAdultLivingHumanPed(e)) continue;
        const Vector3 p  = nat::getEntityCoords(e);
        const float   dx = center.x - p.x, dy = center.y - p.y, dz = center.z - p.z;
        const float   d  = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > kObserverRadius) continue;
        bool sees = false;
        if (los) for (const auto& a : th.actors()) sees = sees || vh::invoke<BOOL>(kNidLosEntity, e, a.ped, 17, FALSE) != FALSE;
        // GET_ENTITY_HEADING is in radians here, 0 = +Y, counter-clockwise.
        const float h    = nat::getEntityHeading(e);
        const float flat = std::max(0.01f, std::sqrt(dx * dx + dy * dy));
        const float dot  = (-std::sin(h) * dx + std::cos(h) * dy) / flat;
        out.push_back(Obj().str("entity", hexOf(e)).boolean("isPlayer", e == player).number("distance", d)
                          .boolean("lineOfSight", sees).boolean("facing", dot > 0.35f)
                          .boolean("sameInterior", nat::getInteriorFromEntity(e) == inter)
                          .boolean("sameRoom", nat::getInteriorFromEntity(e) == inter && roomKey(e) == room).done());
    }
    return extapi::arrayOf(out);
}

static void publishScene(int g, ULONGLONG nowMs) {
    Track& t = g_tracks[g];
    const OStimThread& th = threadOf(g);
    extapi::ScenePublished s;
    s.state        = stateJson(g);
    s.participants = participantsJson(th);
    s.transitions  = transitionsJson(th);
    s.observers    = t.observers;
    t.stateMs      = nowMs;
    extapi::hub().putScene(t.id, std::move(s));
}

static Obj ev(const Track& t) { Obj o; o.str("sceneId", t.id); return o; }

static void endTrack(int g, const char* fallbackReason) {
    Track& t = g_tracks[g];
    auto&  hub = extapi::hub();
    std::string reason = g_endReason[g].empty() ? fallbackReason : g_endReason[g];
    for (size_t i = 0; i < t.feel.size() && i < t.peds.size(); ++i) {  // "End on climax" stops the scene in the same frame
        if (t.feel[i].climaxing)
            hub.emit("actor.climax_ended", ev(t).str("entity", hexOf(t.peds[i])).boolean("isPlayer", t.peds[i] == nat::playerPedId())
                                               .integer("count", t.feel[i].climaxes).done());
    }
    for (const Ped& p : t.peds) {
        const bool gone = !nat::doesEntityExist(p);
        if (gone || nat::isPedDeadOrDying(p)) {
            hub.emit("actor.unavailable", ev(t).str("entity", hexOf(p)).str("reason", gone ? "despawned" : "dead").done());
            if (g_endReason[g].empty()) reason = "actor_unavailable";
        }
    }
    hub.dropScene(t.id);
    std::vector<std::string> who;
    for (const Ped& p : t.peds) who.push_back(quote(hexOf(p)));
    hub.emit("scene.ended", ev(t).str("reason", reason).number("durationSec", t.elapsed).boolean("hadAftercare", t.aftercare)
                                .str("origin", t.origin).raw("participants", extapi::arrayOf(who)).done());
    if (g_cfg.redressOnEnd) {
        for (size_t i = 0; i < t.peds.size(); ++i) {
            if (i < t.undressed.size() && t.undressed[i])
                hub.emit("outfit.restore_started", ev(t).str("entity", hexOf(t.peds[i])).done());
        }
    }
    if (g == 0 && g_cfg.enablePrivateArchive && t.elapsed >= 2.0f) hub.emit("archive.entry_created", ev(t).done());
    t = Track{};
    g_endReason[g].clear();
    g_navByApi[g] = false;
    if (g == 0) g_pausedByApi = false;
}

// Excitement, climax, afterglow, stamina and pace, compared with the last frame.
static bool trackFeelings(Track& t, const OStimThread& th) {
    auto&       hub   = extapi::hub();
    bool        news  = false;
    const auto& cast  = th.actors();
    t.feel.resize(cast.size());
    for (size_t i = 0; i < cast.size(); ++i) {
        const ThreadActorState& a = cast[i];
        Feel&                   f = t.feel[i];
        const auto say = [&](const char* name, Obj&& o) { hub.emit(name, o.done()); news = true; };
        const auto who = [&] { Obj o = ev(t); o.str("entity", hexOf(a.ped)).boolean("isPlayer", a.isPlayer); return o; };

        const int stage = stageOf(a.excitement, f.stage);
        // At the climax itself the climax event says it all, and what follows is the afterglow's.
        if (stage != f.stage && !a.isClimaxing) {
            const bool rising = stage > f.stage;
            say("actor.excitement_changed", std::move(who().str("stage", kStages[stage]).str("before", kStages[f.stage])
                                                           .boolean("rising", rising).number("excitement", a.excitement)));
        }
        f.stage = stage;
        if (a.climaxCount > f.climaxes || (a.isClimaxing && !f.climaxing)) {
            say("actor.climax_started", std::move(who().integer("count", a.climaxCount)));
        }
        if (!a.isClimaxing && f.climaxing) say("actor.climax_ended", std::move(who().integer("count", a.climaxCount)));
        if (a.isAfterglow != f.afterglow) say(a.isAfterglow ? "actor.afterglow_started" : "actor.afterglow_ended", who());
        const bool tired = a.stamina < (f.tired ? 0.60f : 0.35f);
        if (tired != f.tired) say(tired ? "actor.tired" : "actor.recovered", std::move(who().number("stamina", a.stamina)));
        f.climaxes  = a.climaxCount;
        f.climaxing = a.isClimaxing;
        f.afterglow = a.isAfterglow;
        f.tired     = tired;
    }
    return news;
}

static void track(int g, ULONGLONG nowMs) {
    Track& t = g_tracks[g];
    const OStimThread& th = threadOf(g);
    auto& hub = extapi::hub();

    if (t.active && !th.isActive()) { endTrack(g, "ended"); return; }
    if (!th.isActive()) return;

    // The clock went back: this thread was stopped and started again within one frame.
    if (t.active && th.sceneElapsedSec() + 0.02f < t.elapsed) endTrack(g, "replaced");

    std::vector<Ped>  peds;
    std::vector<bool> undressed;
    for (const auto& a : th.actors()) { peds.push_back(a.ped); undressed.push_back(a.undressed); }

    const bool fresh = !t.active;
    bool       dirty = fresh;
    if (fresh) {
        t           = Track{};
        t.active    = true;
        t.id        = "ostim_" + std::to_string(g_bootTag) + "_" + std::to_string(++g_serial);
        t.origin    = !g_nextOrigin[g].empty() ? g_nextOrigin[g] : (g == 0 ? "ostimgta_menu" : "onights");
        g_nextOrigin[g].clear();
        t.peds      = peds;
        t.undressed = std::vector<bool>(peds.size(), false);
        t.node      = th.currentNode();
        t.autoMode  = th.isAutoMode();
        t.furnType  = th.furniture().type;
        t.furnEntity = th.furniture().entity;
        t.anchor    = th.anchorPos();
        t.speed     = th.speedIndex();
        publishScene(g, nowMs);
        hub.emit("scene.started", ev(t).raw("scene", stateJson(g)).done());
        if (t.furnEntity.valid())
            hub.emit(th.furniture().isVehicle ? "environment.vehicle_selected" : "environment.furniture_selected",
                     ev(t).str("furniture", t.furnType).str("entity", hexOf(t.furnEntity)).done());
    }

    if (peds != t.peds) {
        const auto holds = [](const std::vector<Ped>& v, const Ped& p) { return std::find(v.begin(), v.end(), p) != v.end(); };
        for (const Ped& p : t.peds) if (!holds(peds, p)) hub.emit("actor.left", ev(t).str("entity", hexOf(p)).done());
        const std::vector<Ped> old = t.peds;
        t.peds = peds;
        t.undressed.assign(peds.size(), false);
        t.feel.clear();
        for (const auto& a : th.actors()) t.feel.push_back({stageOf(a.excitement, 0), a.climaxCount, a.isClimaxing, a.isAfterglow, a.stamina < 0.35f});
        publishScene(g, nowMs);
        for (const Ped& p : peds) if (!holds(old, p)) hub.emit("actor.joined", ev(t).str("entity", hexOf(p)).done());
        dirty = true;
    }
    for (size_t i = 0; i < undressed.size(); ++i) {
        if (undressed[i] != t.undressed[i]) {
            t.undressed[i] = undressed[i];
            hub.emit("appearance.changed", ev(t).str("entity", hexOf(peds[i])).boolean("undressed", undressed[i]).done());
            dirty = true;
        }
    }

    const bool moved = th.currentNode() != t.node;
    if (moved) {
        const SceneNode* from = t.node;
        t.node = th.currentNode();
        publishScene(g, nowMs);
        const char* by = g_navByApi[g] ? "api" : (th.isAutoMode() ? "automatic" : "manual");
        if (t.node && t.node->isTransition) {
            hub.emit("scene.transition_started", ev(t).str("by", by).str("to", t.node->destination).done());
        } else {
            if (from && from->isTransition) hub.emit("scene.transition_completed", ev(t).str("by", by).raw("animation", animationJson(t.node)).done());
            else hub.emit("scene.animation_changed", ev(t).str("by", by).raw("animation", animationJson(t.node)).done());
            g_navByApi[g] = false;
        }
        if (from && from->seqLen >= 2 && from->seqPos == from->seqLen)
            hub.emit("scene.sequence_completed", ev(t).str("sequence", from->seqHead).done());
        dirty = true;
    }
    if (th.speedIndex() != t.speed) {
        // A new animation brings its own pace along: only a change within one is news.
        if (!moved && !fresh)
            hub.emit("scene.pace_changed", ev(t).integer("speed", th.speedIndex()).integer("speedCount", th.speedCount())
                                               .boolean("faster", th.speedIndex() > t.speed).done());
        t.speed = th.speedIndex();
        dirty   = true;
    }
    if (trackFeelings(t, th)) dirty = true;
    if (th.isPaused() != t.paused) {
        t.paused = th.isPaused();
        dirty    = true;
        publishScene(g, nowMs);
        hub.emit(t.paused ? "scene.paused" : "scene.resumed",
                 ev(t).str("by", g == 0 && g_photoMode.isFrozen() ? "photomode" : "api").done());
    }
    if (th.isAutoMode() != t.autoMode) {
        t.autoMode = th.isAutoMode();
        dirty      = true;
        hub.emit("scene.automatic_mode_changed", ev(t).boolean("automatic", t.autoMode).done());
    }
    if (th.isInAftercareMode() && !t.aftercare) {
        t.aftercare = true;
        dirty       = true;
        publishScene(g, nowMs);
        hub.emit("aftercare.started", ev(t).done());
    }
    if (const auto& f = th.furniture(); f.type != t.furnType || f.entity != t.furnEntity) {
        t.furnType   = f.type;
        t.furnEntity = f.entity;
        t.anchor     = th.anchorPos();
        dirty        = true;
        hub.emit(f.isVehicle ? "environment.vehicle_selected" : "environment.furniture_selected",
                 ev(t).str("furniture", f.type == "none" ? "" : f.type).str("entity", f.entity.valid() ? hexOf(f.entity) : "").done());
    }
    t.elapsed = th.sceneElapsedSec();

    if (nowMs - t.observersMs >= kObserversEveryMs) {
        t.observersMs = nowMs;
        const std::string o = observersJson(g, th);
        if (o != t.observers) {
            t.observers = o;
            hub.emit("scene.observers", ev(t).raw("observers", o).done());
            dirty = true;
        }
        if (t.furnEntity.valid()) {
            if (!nat::doesEntityExist(t.furnEntity)) {
                hub.emit("environment.furniture_unavailable", ev(t).str("furniture", t.furnType).done());
                t.furnEntity = th.furniture().entity;
            } else if (th.furniture().isVehicle) {
                const Vector3 v = nat::getEntityCoords(t.furnEntity);
                const float dx = v.x - th.furniture().pos.x, dy = v.y - th.furniture().pos.y;
                static ULONGLONG lastMoved = 0;
                if (dx * dx + dy * dy > 36.0f && nowMs - lastMoved > 10000ULL) {
                    lastMoved = nowMs;
                    hub.emit("environment.vehicle_moved", ev(t).str("entity", hexOf(t.furnEntity)).done());
                }
            }
        }
    }
    if (dirty || nowMs - t.stateMs >= kStateEveryMs) publishScene(g, nowMs);
}

static void trackSocial() {
    const SocialStatusSnapshot& s = g_social.status();
    if (!g_tracks[0].active) { g_lastSocial = s; return; }
    if (s.watchingCount != g_lastSocial.watchingCount || s.filmingCount != g_lastSocial.filmingCount ||
        s.fleeingCount != g_lastSocial.fleeingCount || s.reportCount != g_lastSocial.reportCount) {
        extapi::hub().emit("social.reaction", ev(g_tracks[0]).integer("watching", s.watchingCount).integer("filming", s.filmingCount)
                                                  .integer("leaving", s.fleeingCount).integer("reports", s.reportCount).done());
    }
    if (s.wantedLevelApplied > g_lastSocial.wantedLevelApplied || s.totalFinesApplied > g_lastSocial.totalFinesApplied) {
        extapi::hub().emit("social.authority_response",
                           ev(g_tracks[0]).integer("wanted", s.wantedLevelApplied).integer("fines", s.totalFinesApplied).done());
    }
    g_lastSocial = s;
}

// ---- Commands --------------------------------------------------------------------------------------------------
struct Resolved {
    std::vector<Ped> peds;
    const SceneNode* node       = nullptr;
    bool             hasPlayer  = false;
    bool             slotsFixed = false;
    std::string      origin;
    std::string      code, message;
    bool fail(const char* c, std::string m) { code = c; message = std::move(m); return false; }
};

static bool resolve(const std::string& json, Resolved& r) {
    JsonValue v;
    if (!parseJson(json, v) || !v.isObject()) return r.fail("bad_request", "the request isn't a JSON object");
    if (!v["agreed"].isBool() || !v["agreed"].asBool()) return r.fail("agreement_required", "every participant has to agree first");
    if (!g_engineReady) return r.fail("engine_unavailable", "this game build isn't supported by OStimGTA");
    if (g_graph.playableSceneCount() == 0) return r.fail("no_scenes", "no animation packs are installed");
    const auto& ids = v["participants"].asArray();
    if (ids.size() < 2 || ids.size() > static_cast<size_t>(skel::kMaxActors))
        return r.fail("bad_participants", "between 2 and 8 participants are needed");
    const Ped player = nat::playerPedId();
    for (const JsonValue& id : ids) {
        Ped p{};
        if (id.asString() == "player") p = player;
        else if (!extapi::parseEntityHex(id.asString(), p.a, p.b)) return r.fail("bad_participants", "not an entity: " + id.asString());
        if (std::find(r.peds.begin(), r.peds.end(), p) != r.peds.end()) return r.fail("bad_participants", "the same participant twice");
        if (!nat::doesEntityExist(p)) return r.fail("actor_not_found", id.asString());
        if (!safety::isAdultLivingHumanPed(p)) return r.fail("actor_not_eligible", id.asString());
        for (int g = 0; g < kGroups; ++g) {
            if (!threadOf(g).isActive()) continue;
            for (const auto& a : threadOf(g).actors()) if (a.ped == p) return r.fail("actor_in_scene", id.asString());
        }
        r.hasPlayer = r.hasPlayer || p == player;
        r.peds.push_back(p);
    }
    const Vector3 c = nat::getEntityCoords(r.peds[0]);
    for (const Ped& p : r.peds) {
        const Vector3 q = nat::getEntityCoords(p);
        const float dx = q.x - c.x, dy = q.y - c.y, dz = q.z - c.z;
        if (dx * dx + dy * dy + dz * dz > kMaxStartDistance * kMaxStartDistance) return r.fail("too_far_apart", hexOf(p));
    }
    if (r.hasPlayer && g_thread.isActive()) return r.fail("scene_active", "the player is already in a scene");
    if (!r.hasPlayer) {
        if (r.peds.size() != 2) return r.fail("unsupported", "scenes without the player are for two people");
        if (g_multiThread.activeCount() >= g_multiThread.maxBgThreads()) return r.fail("scene_limit", "no free background scene");
    }
    const int used = (g_thread.isActive() ? g_thread.actorCount() : 0) + g_multiThread.totalActiveBgActors();
    if (used + static_cast<int>(r.peds.size()) > skel::kMaxActors) return r.fail("scene_limit", "too many people in scenes already");

    const std::string anim = strutil::toLower(v["animation"].asString());
    if (!anim.empty()) {
        r.node = g_graph.findNode(anim);
        if (!r.node || !r.node->hasAnimation || r.node->isTransition) return r.fail("animation_not_found", anim);
        if (r.node->actorCount() != static_cast<int>(r.peds.size())) return r.fail("incompatible_animation", "it's for another number of people");
        // Put each person in a slot that fits: slots that ask for a sex first, then the open ones.
        const size_t n = r.peds.size();
        std::vector<Ped>  slot(n);
        std::vector<bool> filled(n, false), usedPed(n, false);
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t s = 0; s < n; ++s) {
                const std::string& want = r.node->actors[s].intendedSex;
                if (filled[s] || (pass == 0) == want.empty()) continue;
                for (size_t k = 0; k < n && !filled[s]; ++k) {
                    if (usedPed[k]) continue;
                    if (!want.empty() && want != (vicepeds::isPedFemaleSmart(r.peds[k]) ? "female" : "male")) continue;
                    slot[s] = r.peds[k];
                    filled[s] = usedPed[k] = true;
                }
            }
        }
        for (const bool f : filled) if (!f) return r.fail("incompatible_animation", "it doesn't fit these people");
        r.peds       = slot;
        r.slotsFixed = true;
    }
    r.origin = v["origin"].asString();
    if (r.origin.empty() || r.origin.size() > 48) r.origin = "api";
    return true;
}

static void run(const extapi::Command& c) {
    using extapi::Op;
    auto& hub = extapi::hub();
    const auto no = [&](const char* code, const std::string& msg) { hub.complete(c, false, c.scene, code, msg); };

    if (c.op == Op::Validate || c.op == Op::Start) {
        Resolved r;
        if (!resolve(c.arg, r)) return no(r.code.c_str(), r.message);
        if (c.op == Op::Validate) return hub.complete(c, true, "", "", "");
        int group = 0;
        if (r.hasPlayer) {
            g_nextOrigin[0] = r.origin;
            if (!startSceneWithPeds(r.peds, r.node, r.slotsFixed)) {
                g_nextOrigin[0].clear();
                return no("start_failed", g_statusBanner);
            }
        } else {
            std::string why;
            if (!r.node) {
                std::stable_sort(r.peds.begin(), r.peds.end(), [](const Ped& a, const Ped& b) {
                    return !vicepeds::isPedFemaleSmart(a) && vicepeds::isPedFemaleSmart(b);
                });
                r.node = pickBestStartNode(r.peds, "none");
            }
            if (!ensurePoseHookReady()) return no("engine_unavailable", "the animation hook isn't available");
            const int idx = g_multiThread.startExternalScene(r.peds, r.node, g_graph, g_alignDB,
                                                             [](uint8_t grp) { return makeThreadCallbacks(grp); }, &why);
            if (idx < 0) return no("start_failed", why);
            group = idx + 1;
            g_nextOrigin[group] = r.origin;
        }
        track(group, GetTickCount64());
        return hub.complete(c, true, g_tracks[group].id, "", "");
    }

    const int g = groupOf(c.scene);
    if (g < 0 || !threadOf(g).isActive()) return no("scene_not_found", "that scene isn't running");
    OStimThread& th = threadOf(g);

    switch (c.op) {
        case Op::Stop:
            if (c.flags == OSTIM_STOP_AFTERCARE) {
                if (g != 0 || !g_cfg.enableAftercare) return no("aftercare_unavailable", "aftercare is off or not for this scene");
                if (th.isInAftercareMode()) return hub.complete(c, true, c.scene, "", "");
                if (th.isPaused()) return no("scene_paused", "resume it first");
                requestEndActiveScene();
                if (!th.isInAftercareMode()) return no("aftercare_unavailable", "the scene ended without aftercare");
            } else {
                g_endReason[g] = "api_stop";
                if (g == 0) stopActiveScene(g_cfg.redressOnEnd);
                else g_multiThread.stopThread(g - 1, g_cfg.redressOnEnd);
                track(g, GetTickCount64());
            }
            return hub.complete(c, true, c.scene, "", "");

        case Op::Transition: {
            if (th.isInAftercareMode()) return no("scene_ending", "the scene is in aftercare");
            if (th.isPaused()) return no("scene_paused", "resume it first");
            const std::string want = strutil::toLower(c.arg);
            const SceneNode*  src  = th.navigationSourceNode();
            if (!src) return no("incompatible_transition", want);
            for (size_t i = 0; i < src->navigations.size(); ++i) {
                if (src->navigations[i].destination != want) continue;
                const SceneNode* d = g_graph.findNode(want);
                if (!d || !d->hasAnimation || d->actorCount() != th.actorCount()) break;
                g_navByApi[g] = true;
                if (!th.navigateOptionFrom(src, i)) { g_navByApi[g] = false; break; }
                return hub.complete(c, true, c.scene, "", "");
            }
            return no("incompatible_transition", want);
        }

        case Op::Pause:
        case Op::Resume: {
            const bool pause = c.op == Op::Pause;
            if (g == 0 && g_photoMode.isFrozen()) return no("photomode_active", "PhotoMode is holding the scene");
            if (th.isInAftercareMode()) return no("scene_ending", "the scene is in aftercare");
            if (th.isPaused() != pause) {
                th.setPaused(pause);
                g_skelMgr.setThreadActorsPaused(static_cast<uint8_t>(g), pause);
                if (g == 0) g_pausedByApi = pause;
            }
            return hub.complete(c, true, c.scene, "", "");
        }
        default: return no("unsupported", "");
    }
}

static std::string infoJson() {
    std::vector<std::string> packs;
    if (g_availablePacks) {
        for (size_t i = 1; i < g_availablePacks->size(); ++i)
            packs.push_back(Obj().str("name", (*g_availablePacks)[i].label).integer("scenes", (*g_availablePacks)[i].sceneCount).done());
    }
    return Obj().str("plugin", "5.0.0").integer("apiVersion", OSTIM_EXTERNAL_API_VERSION)
        .boolean("ready", g_engineReady && g_graph.playableSceneCount() > 0).boolean("engineReady", g_engineReady)
        .integer("scenes", static_cast<long long>(g_graph.playableSceneCount())).raw("packs", extapi::arrayOf(packs))
        .integer("maxActors", skel::kMaxActors).integer("maxBackgroundScenes", g_multiThread.maxBgThreads())
        .boolean("aftercareEnabled", g_cfg.enableAftercare).boolean("privateMode", g_cfg.privateMode)
        .number("maxStartDistance", kMaxStartDistance).integer("catalogRevision", static_cast<long long>(g_bootTag)).done();
}

static std::string catalogJson() {
    std::vector<std::string> all;
    for (const SceneNode* n : g_graph.searchNodes(0, "", "")) {
        if (!n || n->isTransition || !n->hasAnimation || n->actorCount() <= 0) continue;
        std::vector<std::string> sexes, to;
        for (const auto& a : n->actors) sexes.push_back(quote(a.intendedSex));
        for (const auto& nav : n->navigations) to.push_back(quote(nav.destination));
        all.push_back(Obj().str("id", n->id).str("name", nameOf(n)).str("pack", n->modpack.empty() ? "OStim" : n->modpack)
                          .integer("actors", n->actorCount()).raw("sexes", extapi::arrayOf(sexes)).raw("categories", categoriesOf(*n))
                          .boolean("intimate", g_graph.isNodeSexual(*n)).str("furniture", n->furnitureType)
                          .boolean("vehicle", isVehicleFurniture(n->furnitureType)).str("sequence", n->seqHead)
                          .integer("sequencePos", n->seqPos).integer("sequenceLen", n->seqLen)
                          .raw("transitions", extapi::arrayOf(to)).done());
    }
    return Obj().integer("revision", static_cast<long long>(g_bootTag)).raw("scenes", extapi::arrayOf(all)).done();
}

static void onLoaded() {
    g_bootTag = GetTickCount64() % 100000000ULL;
    uint64_t caps = OSTIM_CAP_READ_SCENES | OSTIM_CAP_CATALOG | OSTIM_CAP_EVENTS | OSTIM_CAP_ACTOR_STATES;
    if (g_engineReady)
        caps |= OSTIM_CAP_START | OSTIM_CAP_STOP | OSTIM_CAP_TRANSITION | OSTIM_CAP_PAUSE | OSTIM_CAP_START_BACKGROUND | OSTIM_CAP_AFTERCARE;
    if (nativeExists(kNidLosEntity)) caps |= OSTIM_CAP_OBSERVERS;
    if (nativeExists(kNidRoomKey)) caps |= OSTIM_CAP_ROOMS;
    extapi::hub().setReady(caps, infoJson(), catalogJson());
    extapi::hub().emit("framework.ready", infoJson());
    logf("External API v%u ready (caps=0x%llX)", OSTIM_EXTERNAL_API_VERSION, static_cast<unsigned long long>(caps));
}

// Once per script frame, before the scenes are advanced.
static void processCommands() {
    extapi::Command c;
    bool dropped = false;
    for (int n = 0; n < 8 && extapi::hub().take(c, dropped); ++n) {
        if (dropped) extapi::hub().complete(c, false, c.scene, "superseded", "the scene was stopped first");
        else run(c);
    }
}

// Once per script frame, after the scenes were advanced.
static void publish(ULONGLONG nowMs) {
    for (int g = 0; g < kGroups; ++g) track(g, nowMs);
    trackSocial();
    static ULONGLONG lastInfo = 0;
    if (nowMs - lastInfo >= 5000ULL) {  // settings changed in the menu
        lastInfo = nowMs;
        static std::string last;
        const std::string now = infoJson();
        if (now != last) {
            const bool first = last.empty();
            last = now;
            extapi::hub().setInfo(now);
            if (!first) extapi::hub().emit("framework.capabilities_changed", now);
        }
    }
}

}  // namespace extapi_engine
