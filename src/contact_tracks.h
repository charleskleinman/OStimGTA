// src/contact_tracks.h — Baked contact tracks: which body segment a hand (mouth, foot) touches and when.
// Written by tools/bake_contacts.py; the file layout is documented there.
//
// The database is built once on the script thread and never changed or freed, so the pose thread reads plain const
// memory through the Track pointer copied into ActorPoseSlot: no locks, no allocation.
// No file, a malformed file or an unknown scene -> no track -> the solver works from distance alone as before.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace ostim::contacts {

enum Effector : uint8_t { EFF_L_HAND = 0, EFF_R_HAND = 1, EFF_MOUTH = 2, EFF_L_FOOT = 3, EFF_R_FOOT = 4, EFF_COUNT = 5 };
enum ContactFlags : uint8_t { CF_ACTION = 1, CF_FULL_CLIP = 2, CF_GENITAL = 4, CF_SELF = 8 };

static constexpr uint32_t kFileVersion = 1;
static constexpr int      kMaxSlots    = 8;   // actor slots per scene, as skel::kMaxActors
static constexpr int      kHandSegs    = 16;  // == skel::kPartnerSegCount
static constexpr int      kSegCount    = 18;  // + L/R foot

struct Contact {
    uint8_t  effTarget;  // high nibble Effector, low nibble target actor slot
    uint8_t  segment;
    uint8_t  flags;
    uint8_t  confidence;
    uint16_t start, end;         // clip phase of the effector's actor, 65535 = duration
    uint8_t  fadeIn, fadeOut;    // 10 ms, centred on start / end
    uint8_t  t;                  // mean position along the segment
    int8_t   offset[3];          // mean effector - segment point, 4 mm units
    uint8_t  spread;             // RMS of the offset, 2 mm units
    uint8_t  action;

    Effector effector() const { return static_cast<Effector>(effTarget >> 4); }
    int      target() const { return effTarget & 15; }
};
static_assert(sizeof(Contact) == 16);

struct ActorTrack {
    const Contact* contacts     = nullptr;
    uint16_t       count        = 0;
    uint8_t        handPartners = 0;  // bit per actor slot this actor's hands touch at any time
    float          durationSec  = 0.0f;
};

struct Track {  // one scene at one speed
    uint8_t    actorCount = 0;
    ActorTrack actors[kMaxSlots];
};

struct Database {
    std::vector<Contact>  contacts;
    std::vector<uint64_t> keys;    // sorted
    std::vector<Track>    tracks;  // parallel to keys
};
inline std::atomic<const Database*> g_db{nullptr};

inline std::unique_ptr<Database> parse(const std::vector<char>& d) {
    struct Header { char magic[4]; uint32_t version, speeds, actors, contacts, nameBytes, hash, reserved; };
    struct SpeedRec { uint64_t key; uint32_t firstActor; uint8_t actorCount; uint8_t pad[3]; };
    struct ActorRec { uint32_t firstContact; uint16_t contactCount; uint16_t pad; float duration; };
    static_assert(sizeof(Header) == 32 && sizeof(SpeedRec) == 16 && sizeof(ActorRec) == 12);

    Header h{};
    if (d.size() < sizeof(h)) return nullptr;
    std::memcpy(&h, d.data(), sizeof(h));
    if (std::memcmp(h.magic, "OCTK", 4) != 0 || h.version != kFileVersion) return nullptr;
    const uint64_t need = sizeof(h) + uint64_t{h.speeds} * sizeof(SpeedRec) + uint64_t{h.actors} * sizeof(ActorRec) +
                          uint64_t{h.contacts} * sizeof(Contact) + h.nameBytes;
    if (need != d.size()) return nullptr;
    uint32_t hash = 0x811c9dc5u;
    for (size_t i = sizeof(h); i < d.size(); ++i) hash = (hash ^ static_cast<uint8_t>(d[i])) * 0x01000193u;
    if (hash != h.hash) return nullptr;

    auto db = std::make_unique<Database>();
    std::vector<SpeedRec> sp(h.speeds);
    std::vector<ActorRec> ac(h.actors);
    db->contacts.resize(h.contacts);
    const char* p = d.data() + sizeof(h);
    auto take = [&p](auto& v) {
        const size_t n = v.size() * sizeof(v[0]);
        if (n != 0) std::memcpy(v.data(), p, n);
        p += n;
    };
    take(sp);
    take(ac);
    take(db->contacts);

    for (const Contact& c : db->contacts) {
        if (c.effector() >= EFF_COUNT || c.target() >= kMaxSlots || c.segment >= kSegCount) return nullptr;
        if (c.effector() <= EFF_R_HAND && c.segment >= kHandSegs) return nullptr;
    }
    db->keys.reserve(h.speeds);
    db->tracks.resize(h.speeds);
    for (uint32_t i = 0; i < h.speeds; ++i) {
        const SpeedRec& s = sp[i];
        if (i > 0 && s.key <= sp[i - 1].key) return nullptr;
        if (s.actorCount == 0 || s.actorCount > kMaxSlots || uint64_t{s.firstActor} + s.actorCount > h.actors) return nullptr;
        db->keys.push_back(s.key);
        Track& t = db->tracks[i];
        t.actorCount = s.actorCount;
        for (int k = 0; k < s.actorCount; ++k) {
            const ActorRec& a = ac[s.firstActor + static_cast<uint32_t>(k)];
            if (uint64_t{a.firstContact} + a.contactCount > h.contacts) return nullptr;
            if (!std::isfinite(a.duration) || a.duration <= 0.0f) return nullptr;
            ActorTrack& at = t.actors[k];
            at.contacts    = db->contacts.data() + a.firstContact;
            at.count       = a.contactCount;
            at.durationSec = a.duration;
            for (int c = 0; c < at.count; ++c) {
                const Contact& ct = at.contacts[c];
                if (ct.target() >= s.actorCount) return nullptr;
                if (ct.effector() <= EFF_R_HAND && ct.target() != k) {
                    at.handPartners |= static_cast<uint8_t>(1u << ct.target());
                }
            }
        }
    }
    return db;
}

// Script thread, before the first scene. A replaced database stays allocated: published poses may point into it.
inline bool load(const std::string& path) {
    std::vector<char> d;
    {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f) return false;
        const std::streamoff n = f.tellg();
        if (n <= 0 || n > (std::streamoff{64} << 20)) return false;
        d.resize(static_cast<size_t>(n));
        f.seekg(0);
        if (!f.read(d.data(), n)) return false;
    }
    std::unique_ptr<Database> db = parse(d);
    if (!db) return false;
    g_db.store(db.release(), std::memory_order_release);
    return true;
}

// Script thread. sceneId is the lowercase file stem (SceneNode::id).
inline const Track* find(const std::string& sceneId, int speedIdx) {
    const Database* db = g_db.load(std::memory_order_acquire);
    if (!db) return nullptr;
    uint64_t key = 0xcbf29ce484222325ull;
    for (const char c : sceneId + "#" + std::to_string(speedIdx)) {
        key = (key ^ static_cast<uint8_t>(c)) * 0x100000001b3ull;
    }
    const auto it = std::lower_bound(db->keys.begin(), db->keys.end(), key);
    return (it != db->keys.end() && *it == key) ? &db->tracks[static_cast<size_t>(it - db->keys.begin())] : nullptr;
}

// Strength 0..1 of a contact at clip time `sec`, with its fades.
inline float strengthAt(const Contact& c, float sec, float durSec, bool looping) {
    if ((c.flags & CF_FULL_CLIP) != 0) return 1.0f;
    const float startSec = (static_cast<float>(c.start) / 65535.0f) * durSec;
    float       len      = (static_cast<float>(c.end) / 65535.0f) * durSec - startSec;
    if (len < 0.0f) len += durSec;
    float x = sec - startSec;
    if (looping) {  // take the copy of the interval whose middle is nearest
        const float mid = 0.5f * len;
        x -= durSec * std::round((x - mid) / durSec);
    }
    auto ramp = [](float v, uint8_t fade) {  // v = seconds inside the edge
        if (fade == 0) return 1.0f;
        const float u = std::clamp(v / (static_cast<float>(fade) * 0.01f) + 0.5f, 0.0f, 1.0f);
        return u * u * (3.0f - 2.0f * u);
    };
    return ramp(x, c.fadeIn) * ramp(len - x, c.fadeOut);
}

struct HandTarget {
    int8_t  actorIdx = -1;  // index into ActivePoseState::actors
    uint8_t segment  = 0;
    uint8_t flags    = 0;   // ContactFlags of the baked contact (CF_GENITAL: fingertip surface fit on a partner)
    float   w        = 0.0f;
};
static constexpr int kMaxHandTargets = 3;  // 2 of the current clip (overlapping fades) + 1 of the clip fading out

// Contacts of one hand right now. clipSec = current time of the actor's clip. Returns the number of targets.
template <class StateT>
inline int gatherHandTargets(const StateT& st, int actorIdx, int actorCount, int hand, double nowSec, float clipSec,
                             HandTarget out[kMaxHandTargets]) {
    const auto& me = st.actors[actorIdx];
    int n = 0;
    auto add = [&](const Track* tr, int slot, float sec, bool looping, float gain, int maxNew, bool fading) {
        if (!tr || slot < 0 || slot >= tr->actorCount || gain <= 1e-4f) return;
        const ActorTrack& at = tr->actors[slot];
        const int first = n;
        for (int i = 0; i < at.count; ++i) {
            const Contact& c = at.contacts[i];
            if (c.effector() > hand) break;  // grouped by effector
            if (c.effector() != hand) continue;
            // A weakly supported contact only leans on the per-frame guess instead of replacing it
            const float w = gain * strengthAt(c, sec, at.durationSec, looping) *
                            std::min(1.0f, static_cast<float>(c.confidence) / 140.0f);
            if (!(w > 1e-4f)) continue;
            // Who plays the target slot: prefer an actor in the same phase as us (both on the current clip, or both
            // on the one fading out); the other kind covers the moment when only some actors have switched yet.
            int who = -1;
            for (int k = 0; k < actorCount; ++k) {
                const auto& a = st.actors[k];
                if (!a.active) continue;
                const bool cur  = a.contactTrack == tr && a.sceneSlot == c.target();
                const bool prev = a.prevContactTrack == tr && a.prevSceneSlot == c.target();
                if (fading ? prev : cur) { who = k; break; }
                if ((cur || prev) && who < 0) who = k;
            }
            if (who < 0) continue;
            int at2 = n;
            if (n - first >= maxNew || n >= kMaxHandTargets) {
                at2 = first;
                for (int k = first + 1; k < n; ++k) if (out[k].w < out[at2].w) at2 = k;
                if (at2 >= n || out[at2].w >= w) continue;
            } else {
                ++n;
            }
            out[at2].actorIdx = static_cast<int8_t>(who);
            out[at2].segment  = c.segment;
            out[at2].flags    = c.flags;
            out[at2].w        = w;
        }
    };
    float alpha = 1.0f;  // same clip crossfade as sampleActorPoseInto
    if (me.prevClip && me.fadeDurationSec > 1e-4f) {
        const float elapsed = static_cast<float>(nowSec - me.fadeStartQpcSec);
        if (elapsed >= 0.0f && elapsed < me.fadeDurationSec) alpha = elapsed / me.fadeDurationSec;
    }
    add(me.contactTrack, me.sceneSlot, clipSec, me.looping, alpha, 2, false);
    if (alpha < 1.0f) add(me.prevContactTrack, me.prevSceneSlot, me.prevClipTime, false, 1.0f - alpha, 1, true);
    return n;
}

// Selection bonus (subtracted from a squared distance) for a partner this actor's hands touch in this clip
template <class SlotT>
inline float partnerPriority(const SlotT& me, const SlotT& partner) {
    const Track* tr = me.contactTrack;
    if (!tr || partner.contactTrack != tr || me.sceneSlot < 0 || me.sceneSlot >= tr->actorCount) return 0.0f;
    if (partner.sceneSlot < 0 || partner.sceneSlot >= tr->actorCount) return 0.0f;
    return ((tr->actors[me.sceneSlot].handPartners >> partner.sceneSlot) & 1u) != 0u ? 1.0e4f : 0.0f;
}

}  // namespace ostim::contacts
