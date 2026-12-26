// sdk/ostim_external_api.h - OStimGTA external integration API (C ABI, version 1).
//
// Lets another plugin in the same game process observe OStimGTA scenes and ask for scene changes without key
// simulation, log parsing or memory offsets. This header is self-contained: copy it into your project.
//
//   typedef const OStimExternalApi* (OSTIM_API_CALL *OStimGetExternalApiFn)(uint32_t wantedVersion);
//   auto get = (OStimGetExternalApiFn)GetProcAddress(ostimModule, OSTIM_EXTERNAL_API_EXPORT);
//   const OStimExternalApi* api = get ? get(OSTIM_EXTERNAL_API_VERSION) : nullptr;   // null: not supported
//
// THREADS   Every function may be called from any thread and never waits for the game. Reads return the state
//           published on the last script frame. Mutations are queued and run on OStimGTA's script fiber.
// COMMANDS  A mutation returns a command id (0 = refused: queue full, or OStimGTA is shutting down). The id only
//           acknowledges it. The outcome comes as a "command.completed" event with the same commandId.
// STRINGS   All data is UTF-8 JSON. Read functions copy it into `buf` (NUL-terminated) and return the length needed
//           without the NUL; call again with a bigger buffer when that is >= cap. A negative value: OSTIM_ERR_*.
// EVENTS    The callback runs on the game's script thread: copy the text and return at once. Never subscribe or
//           unsubscribe from inside it.
// LIFETIME  "framework.shutdown" is the last event before the module can be unloaded: drop the table pointer inside
//           that callback. Hold your own lock around calls into the table so none is in progress when it returns.
//
// OStimGTA's own eligibility rules (living adult humans only) are checked again for every request made here and
// can't be turned off through this interface.
//
// SPDX-License-Identifier: GPL-3.0-only
#ifndef OSTIM_EXTERNAL_API_H
#define OSTIM_EXTERNAL_API_H

#include <stdint.h>

#define OSTIM_EXTERNAL_API_VERSION 1u
#define OSTIM_EXTERNAL_API_EXPORT  "OStimGTA_GetExternalApi"

#if defined(_WIN32)
#define OSTIM_API_CALL __cdecl
#else
#define OSTIM_API_CALL
#endif

// GetCapabilities() bits
#define OSTIM_CAP_READ_SCENES       (1ull << 0)
#define OSTIM_CAP_CATALOG           (1ull << 1)
#define OSTIM_CAP_EVENTS            (1ull << 2)
#define OSTIM_CAP_START             (1ull << 3)
#define OSTIM_CAP_STOP              (1ull << 4)
#define OSTIM_CAP_TRANSITION        (1ull << 5)
#define OSTIM_CAP_PAUSE             (1ull << 6)
#define OSTIM_CAP_START_BACKGROUND  (1ull << 7)   // scenes without the player
#define OSTIM_CAP_OBSERVERS         (1ull << 8)   // GetSceneObservers with line of sight
#define OSTIM_CAP_ROOMS             (1ull << 9)   // observers' sameRoom is a real room check
#define OSTIM_CAP_AFTERCARE         (1ull << 10)
// Participants carry "excitement" (0-100), "stage" (calm, warming, building, close), "climaxing", "climaxCount",
// "afterglow" and "stamina" (0-1), scenes "speed" and "speedCount", and these events exist:
//   actor.excitement_changed {entity,isPlayer,stage,before,rising,excitement}   actor.climax_started / _ended {..,count}
//   actor.afterglow_started / _ended   actor.tired / actor.recovered {..,stamina}   scene.pace_changed {speed,speedCount,faster}
#define OSTIM_CAP_ACTOR_STATES      (1ull << 11)

// StopScene flags
#define OSTIM_STOP_IMMEDIATE  0u   // end now (skips and ends aftercare)
#define OSTIM_STOP_AFTERCARE  1u   // go into aftercare first; fails with "aftercare_unavailable" when it can't

#define OSTIM_ERR_NOT_READY   (-1)
#define OSTIM_ERR_NOT_FOUND   (-2)
#define OSTIM_ERR_ARGUMENT    (-3)

#ifdef __cplusplus
extern "C" {
#endif

typedef void (OSTIM_API_CALL *OStimSceneEventFn)(const char* json, uint32_t length, void* user);

typedef struct OStimExternalApi {
    uint32_t size;      // sizeof(OStimExternalApi) as OStimGTA was built; check before using later additions
    uint32_t version;

    uint32_t (OSTIM_API_CALL *GetApiVersion)(void);
    uint64_t (OSTIM_API_CALL *GetCapabilities)(void);

    // {"plugin","apiVersion","ready","engineReady","scenes","packs":[{"name","scenes"}],"maxActors",
    //  "maxBackgroundScenes","aftercareEnabled","privateMode","catalogRevision","maxStartDistance"}
    int32_t (OSTIM_API_CALL *GetFrameworkInfo)(char* buf, uint32_t cap);
    // {"revision",N,"scenes":[{"id","name","pack","actors","sexes":[..],"categories":[..],"intimate","furniture",
    //  "vehicle","sequence","sequencePos","sequenceLen","transitions":[ids]}]}
    int32_t (OSTIM_API_CALL *GetSceneCatalog)(char* buf, uint32_t cap);
    // [scene state, ...]
    int32_t (OSTIM_API_CALL *GetActiveScenes)(char* buf, uint32_t cap);
    int32_t (OSTIM_API_CALL *GetSceneState)(const char* sceneId, char* buf, uint32_t cap);
    int32_t (OSTIM_API_CALL *GetSceneParticipants)(const char* sceneId, char* buf, uint32_t cap);
    int32_t (OSTIM_API_CALL *GetAvailableTransitions)(const char* sceneId, char* buf, uint32_t cap);
    // [{"entity","isPlayer","distance","lineOfSight","facing","sameInterior","sameRoom"}], refreshed once a second
    int32_t (OSTIM_API_CALL *GetSceneObservers)(const char* sceneId, char* buf, uint32_t cap);

    // {"participants":["player"|"<32 hex>", ...], "animation":"<id>"|"", "agreed":true, "origin":"<your mod>"}
    // Entities are the script handle as 32 hex digits (first cell, then second). `agreed` is the caller's statement
    // that every participant agreed: without it the request is refused.
    uint64_t (OSTIM_API_CALL *ValidateSceneRequest)(const char* requestJson);
    uint64_t (OSTIM_API_CALL *StartScene)(const char* requestJson);
    uint64_t (OSTIM_API_CALL *StopScene)(const char* sceneId, uint32_t flags);
    uint64_t (OSTIM_API_CALL *TransitionScene)(const char* sceneId, const char* animationId);
    uint64_t (OSTIM_API_CALL *PauseScene)(const char* sceneId);
    uint64_t (OSTIM_API_CALL *ResumeScene)(const char* sceneId);

    // 1 on success, 0 when refused (up to 8 subscribers).
    int32_t (OSTIM_API_CALL *SubscribeSceneEvents)(OStimSceneEventFn callback, void* user);
    int32_t (OSTIM_API_CALL *UnsubscribeSceneEvents)(OStimSceneEventFn callback, void* user);
} OStimExternalApi;

typedef const OStimExternalApi* (OSTIM_API_CALL *OStimGetExternalApiFn)(uint32_t wantedVersion);

#ifdef __cplusplus
}
#endif
#endif  // OSTIM_EXTERNAL_API_H
