// src/external_api.h - External integration API, engine-independent half: command queue, published state, events.
//
// Knows nothing about the scene engine, so it can be unit-tested on any platform. The engine half
// (external_api_engine.inc, included by OStimGTA.cpp) runs on the script fiber: it drains the queue, publishes
// state and raises events. See sdk/ostim_external_api.h for the public contract.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "ostim_external_api.h"

namespace ostim::extapi {

// ---- Small JSON writer -----------------------------------------------------------------------------------------
inline std::string quote(const std::string& s) {
    std::string o = "\"";
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"':  o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof(b), "\\u%04x", c);
                    o += b;
                } else {
                    o += ch;
                }
        }
    }
    return o + "\"";
}

class Obj {
public:
    Obj& raw(const char* key, const std::string& json) {
        if (body_.size() > 1) body_ += ',';
        body_ += quote(key);
        body_ += ':';
        body_ += json;
        return *this;
    }
    Obj& str(const char* key, const std::string& v) { return raw(key, quote(v)); }
    Obj& boolean(const char* key, bool v) { return raw(key, v ? "true" : "false"); }
    Obj& integer(const char* key, long long v) { return raw(key, std::to_string(v)); }
    Obj& number(const char* key, double v) {
        if (!(v > -1e15 && v < 1e15)) v = 0.0;  // NaN and infinities aren't JSON
        char b[40];
        std::snprintf(b, sizeof(b), "%.3f", v);
        for (char& c : b) if (c == ',') c = '.';  // whatever the C locale
        return raw(key, b);
    }
    std::string done() const { return body_ + "}"; }

private:
    std::string body_ = "{";
};

inline std::string arrayOf(const std::vector<std::string>& items) {
    std::string o = "[";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i) o += ',';
        o += items[i];
    }
    return o + "]";
}

inline std::string entityHex(uint64_t a, uint64_t b) {
    char s[40];
    std::snprintf(s, sizeof(s), "%016llx%016llx", static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
    return s;
}

inline bool parseEntityHex(const std::string& s, uint64_t& a, uint64_t& b) {
    a = b = 0;
    if (s.size() != 32) return false;
    for (size_t i = 0; i < 32; ++i) {
        const char c = s[i];
        uint64_t v;
        if (c >= '0' && c <= '9') v = static_cast<uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v = static_cast<uint64_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = static_cast<uint64_t>(c - 'A' + 10);
        else return false;
        uint64_t& t = i < 16 ? a : b;
        t = (t << 4) | v;
    }
    return a != 0 || b != 0;
}

// ---- Command queue ---------------------------------------------------------------------------------------------
enum class Op : uint8_t { Validate, Start, Stop, Transition, Pause, Resume };

inline const char* opName(Op op) {
    switch (op) {
        case Op::Validate:   return "validate";
        case Op::Start:      return "start";
        case Op::Stop:       return "stop";
        case Op::Transition: return "transition";
        case Op::Pause:      return "pause";
        case Op::Resume:     return "resume";
    }
    return "?";
}

struct Command {
    uint64_t    id = 0;
    Op          op = Op::Validate;
    std::string scene;  // scene id (all but validate / start)
    std::string arg;    // request JSON or animation id
    uint32_t    flags = 0;
};

struct ScenePublished {
    std::string state, participants, transitions = "[]", observers = "[]";
};

class Hub {
public:
    static constexpr size_t kMaxQueued      = 64;
    static constexpr size_t kMaxSubscribers = 8;
    static constexpr size_t kMaxRequest     = 16 * 1024;

    // --- any thread ---
    uint64_t submit(Op op, const char* scene, const char* arg, uint32_t flags = 0) {
        Command c;
        c.op    = op;
        c.scene = scene ? scene : "";
        c.arg   = arg ? arg : "";
        c.flags = flags;
        if (c.arg.size() > kMaxRequest || c.scene.size() > 128) return 0;
        std::lock_guard<std::mutex> lk(mu_);
        if (stopping_ || !ready_) return 0;
        if (op == Op::Stop) {
            // A stop overrides whatever is still queued for that scene, and goes ahead of everything else.
            std::deque<Command> keep;
            for (Command& q : queue_) {
                if (q.scene == c.scene && q.op != Op::Stop) dropped_.push_back(std::move(q));
                else keep.push_back(std::move(q));
            }
            queue_.swap(keep);
            c.id = nextId_++;
            size_t at = 0;
            while (at < queue_.size() && queue_[at].op == Op::Stop) ++at;
            queue_.insert(queue_.begin() + static_cast<std::ptrdiff_t>(at), std::move(c));
            return nextId_ - 1;
        }
        if (queue_.size() >= kMaxQueued) return 0;
        c.id = nextId_++;
        queue_.push_back(std::move(c));
        return nextId_ - 1;
    }

    int32_t copy(const std::string& s, char* buf, uint32_t cap) const {
        if (buf && cap > 0) {
            const size_t n = s.size() < cap ? s.size() : cap - 1u;
            std::memcpy(buf, s.data(), n);
            buf[n] = '\0';
        }
        return static_cast<int32_t>(s.size());
    }
    int32_t readInfo(char* b, uint32_t c) const {
        std::lock_guard<std::mutex> lk(mu_);
        return info_.empty() ? OSTIM_ERR_NOT_READY : copy(info_, b, c);
    }
    int32_t readCatalog(char* b, uint32_t c) const {
        std::lock_guard<std::mutex> lk(mu_);
        return catalog_.empty() ? OSTIM_ERR_NOT_READY : copy(catalog_, b, c);
    }
    int32_t readActive(char* b, uint32_t c) const {
        std::lock_guard<std::mutex> lk(mu_);
        if (!ready_) return OSTIM_ERR_NOT_READY;
        std::vector<std::string> all;
        for (const auto& kv : scenes_) all.push_back(kv.second.state);
        return copy(arrayOf(all), b, c);
    }
    int32_t readScene(const char* id, std::string ScenePublished::*field, char* b, uint32_t c) const {
        if (!id) return OSTIM_ERR_ARGUMENT;
        std::lock_guard<std::mutex> lk(mu_);
        if (!ready_) return OSTIM_ERR_NOT_READY;
        const auto it = scenes_.find(id);
        return it == scenes_.end() ? OSTIM_ERR_NOT_FOUND : copy(it->second.*field, b, c);
    }
    uint64_t capabilities() const { return caps_.load(std::memory_order_relaxed); }

    bool subscribe(OStimSceneEventFn fn, void* user) {
        if (!fn) return false;
        std::lock_guard<std::mutex> lk(subMu_);
        for (const Sub& s : subs_) if (s.fn == fn && s.user == user) return true;
        if (subs_.size() >= kMaxSubscribers || down_) return false;
        subs_.push_back({fn, user});
        return true;
    }
    bool unsubscribe(OStimSceneEventFn fn, void* user) {
        std::lock_guard<std::mutex> lk(subMu_);  // also waits for a callback in progress
        for (size_t i = 0; i < subs_.size(); ++i) {
            if (subs_[i].fn == fn && subs_[i].user == user) {
                subs_.erase(subs_.begin() + static_cast<std::ptrdiff_t>(i));
                return true;
            }
        }
        return false;
    }

    // --- script fiber ---
    void setReady(uint64_t caps, std::string info, std::string catalog) {
        std::lock_guard<std::mutex> lk(mu_);
        caps_.store(caps, std::memory_order_relaxed);
        info_    = std::move(info);
        catalog_ = std::move(catalog);
        ready_   = true;
    }
    void setInfo(std::string info) {
        std::lock_guard<std::mutex> lk(mu_);
        info_ = std::move(info);
    }
    bool take(Command& out, bool& dropped) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!dropped_.empty()) {
            out = std::move(dropped_.front());
            dropped_.pop_front();
            dropped = true;
            return true;
        }
        if (queue_.empty()) return false;
        out = std::move(queue_.front());
        queue_.pop_front();
        dropped = false;
        return true;
    }
    void putScene(const std::string& id, ScenePublished s) {
        std::lock_guard<std::mutex> lk(mu_);
        scenes_[id] = std::move(s);
    }
    void dropScene(const std::string& id) {
        std::lock_guard<std::mutex> lk(mu_);
        scenes_.erase(id);
    }
    // Sends {"event":type,"seq":n, ...fields}. `fields` is a finished object.
    void emit(const char* type, const std::string& fields) {
        std::lock_guard<std::mutex> lk(subMu_);
        if (subs_.empty()) return;
        std::string j = Obj().str("event", type).integer("seq", static_cast<long long>(++seq_)).done();
        if (fields.size() > 2) {
            j.back() = ',';
            j.append(fields, 1, std::string::npos);
        }
        for (const Sub& s : subs_) s.fn(j.c_str(), static_cast<uint32_t>(j.size()), s.user);
    }
    void complete(const Command& c, bool ok, const std::string& scene, const char* code, const std::string& message) {
        Obj o;
        o.integer("commandId", static_cast<long long>(c.id)).str("op", opName(c.op)).boolean("ok", ok).str("sceneId", scene);
        if (!ok) o.raw("error", Obj().str("code", code).str("message", message).done());
        emit("command.completed", o.done());
    }

    // --- module unload ---
    void shutdown() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stopping_ = true;
            ready_    = false;
            queue_.clear();
            dropped_.clear();
            scenes_.clear();
        }
        emit("framework.shutdown", "{}");
        std::lock_guard<std::mutex> lk(subMu_);
        down_ = true;
        subs_.clear();
    }

private:
    struct Sub {
        OStimSceneEventFn fn;
        void*             user;
    };
    mutable std::mutex                    mu_;
    std::mutex                            subMu_;
    std::deque<Command>                   queue_, dropped_;
    std::map<std::string, ScenePublished> scenes_;
    std::vector<Sub>                      subs_;
    std::string                           info_, catalog_;
    std::atomic<uint64_t>                 caps_{0};
    uint64_t                              nextId_ = 1, seq_ = 0;
    bool                                  ready_ = false, stopping_ = false, down_ = false;
};

inline Hub& hub() {
    static Hub h;
    return h;
}

// ---- The exported table ----------------------------------------------------------------------------------------
inline const OStimExternalApi* table() {
    static const OStimExternalApi t = [] {
        OStimExternalApi a{};
        a.size    = sizeof(OStimExternalApi);
        a.version = OSTIM_EXTERNAL_API_VERSION;
        a.GetApiVersion    = []() -> uint32_t { return OSTIM_EXTERNAL_API_VERSION; };
        a.GetCapabilities  = []() -> uint64_t { return hub().capabilities(); };
        a.GetFrameworkInfo = [](char* b, uint32_t c) -> int32_t { return hub().readInfo(b, c); };
        a.GetSceneCatalog  = [](char* b, uint32_t c) -> int32_t { return hub().readCatalog(b, c); };
        a.GetActiveScenes  = [](char* b, uint32_t c) -> int32_t { return hub().readActive(b, c); };
        a.GetSceneState    = [](const char* s, char* b, uint32_t c) -> int32_t {
            return hub().readScene(s, &ScenePublished::state, b, c);
        };
        a.GetSceneParticipants = [](const char* s, char* b, uint32_t c) -> int32_t {
            return hub().readScene(s, &ScenePublished::participants, b, c);
        };
        a.GetAvailableTransitions = [](const char* s, char* b, uint32_t c) -> int32_t {
            return hub().readScene(s, &ScenePublished::transitions, b, c);
        };
        a.GetSceneObservers = [](const char* s, char* b, uint32_t c) -> int32_t {
            return hub().readScene(s, &ScenePublished::observers, b, c);
        };
        a.ValidateSceneRequest = [](const char* r) -> uint64_t { return hub().submit(Op::Validate, "", r); };
        a.StartScene           = [](const char* r) -> uint64_t { return hub().submit(Op::Start, "", r); };
        a.StopScene            = [](const char* s, uint32_t f) -> uint64_t { return hub().submit(Op::Stop, s, "", f); };
        a.TransitionScene      = [](const char* s, const char* n) -> uint64_t { return hub().submit(Op::Transition, s, n); };
        a.PauseScene           = [](const char* s) -> uint64_t { return hub().submit(Op::Pause, s, ""); };
        a.ResumeScene          = [](const char* s) -> uint64_t { return hub().submit(Op::Resume, s, ""); };
        a.SubscribeSceneEvents = [](OStimSceneEventFn f, void* u) -> int32_t { return hub().subscribe(f, u) ? 1 : 0; };
        a.UnsubscribeSceneEvents = [](OStimSceneEventFn f, void* u) -> int32_t { return hub().unsubscribe(f, u) ? 1 : 0; };
        return a;
    }();
    return &t;
}

}  // namespace ostim::extapi
