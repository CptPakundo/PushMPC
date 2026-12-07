// HDR tier Gaming adapter (round R3): engages and releases HDR10+ Gaming per display behind an interface, so the state
// machine is tested against a fake driver and the real one is only ever read in this round.
//   Pure part (portable, unit-tested in filter/tools/hdr_gaming_test.cpp): IGamingBackend, the crash record store
//   interface (in-memory store only so far) and GamingController, one slot per display (keyed on the DisplayConfig
//   target like hdr_watch.h's TierRecord).
//   Engage: read the current mode, write a crash record (display, prior mode, owner process) BEFORE switching, switch;
//   another app holding the override (RESOURCE_IN_USE) = refused (row 12), record cleared, nothing to undo; the mode the
//   switch call returns becomes the restore target; then a post-engage re-check (rule g: mode read back, caps still
//   Gaming, EDID unchanged), on a mismatch switch back at once. Release: back to the restore target, record cleared.
//   Flap hold: an engage within 2 s of the slot's last change waits (window spanning two displays); releases are never held.
//   Display gone while engaged: no call to a missing display; the restore target is kept and applied when the display
//   returns (fresh display id, only if it still reads Gaming). Suspend: release all. Resume: everything re-decided.
//   A refusal is kept across releases (no retry loop) and clears only when the display leaves or on resume. A display
//   that already reads Gaming before our switch is treated as refused (not ours): no call, no record, no restore target.
//   The post-engage mismatch flag clears when the display leaves, on resume, or when the parsed EDID behind the key changes.
//   Startup: leftover crash records of dead owners are restored (only if the display still reads Gaming); a live owner's
//   record (another player instance) is left alone.
//   Windows part: active DisplayConfig targets (key, GDI source name, connector from outputTechnology) and NvapiBackend
//   (System32 nvapi64.dll via nvapi_QueryInterface; layouts mirror NVIDIA's MIT nvapi headers). Its SetOutputMode is
//   not even resolved unless PM_HDR_GAMING_ALLOW_SET is defined (nothing defines it yet: no real switch is possible).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <string>
#include <vector>
#include "tier.h"

namespace pm::hdr {

// Values of NvAPI_Disp_SetOutputMode / GetOutputMode
enum class OutputMode : int { Sdr = 0, Hdr10 = 1, Hdr10PlusGaming = 2 };
enum class Status { Ok, ResourceInUse, NotFound, Error };

inline const char* ModeText(OutputMode m) { return m == OutputMode::Sdr ? "SDR" : m == OutputMode::Hdr10 ? "HDR10" : m == OutputMode::Hdr10PlusGaming ? "HDR10+ Gaming" : "?"; }
inline const char* StatusText(Status s) { return s == Status::Ok ? "ok" : s == Status::ResourceInUse ? "in use by another app" : s == Status::NotFound ? "not found" : "error"; }

struct IGamingBackend {
    virtual ~IGamingBackend() = default;
    virtual bool Available() = 0;
    virtual Status DisplayIdFor(const std::string& gdiName, uint32_t& id) = 0;
    virtual Status GetCaps(uint32_t id, GpuHdrCaps& caps) = 0;
    virtual Status GetOutputMode(uint32_t id, OutputMode& m) = 0;
    // in: the wanted mode; out: the mode in effect before the call (the driver's semantics)
    virtual Status SetOutputMode(uint32_t id, OutputMode& m) = 0;
    virtual Status GetEdidHash(uint32_t id, uint64_t& hash) = 0;   // FNV-1a 64 of the EDID the GPU sees
};

// Rule (b): the display the GPU reports must be the one whose EDID we parsed. Unknown = disagree (no Gaming on a guess).
inline bool IdsAgree(IGamingBackend& b, uint32_t id, uint64_t recordHash)
{
    uint64_t h = 0;
    return b.GetEdidHash(id, h) == Status::Ok && h == recordHash;
}

struct CrashRecord {
    std::string key, gdiName;
    OutputMode prior = OutputMode::Hdr10;
    uint32_t ownerPid = 0;
    uint64_t ownerStart = 0;   // owner process creation time (FILETIME ticks); 0 = unknown (pid-only liveness)
};
struct ICrashStore {
    virtual ~ICrashStore() = default;
    virtual bool Write(const CrashRecord& r) = 0;              // replaces the record of the same key + owner; false = not stored
    virtual void Clear(const std::string& key, uint32_t ownerPid) = 0;
    virtual std::vector<CrashRecord> Load() = 0;
};
struct MemoryCrashStore : ICrashStore {
    std::vector<CrashRecord> recs;
    bool failWrites = false;
    bool Write(const CrashRecord& r) override { if (failWrites) return false; Clear(r.key, r.ownerPid); recs.push_back(r); return true; }
    void Clear(const std::string& key, uint32_t pid) override
    {
        for (size_t i = 0; i < recs.size();) if (recs[i].key == key && recs[i].ownerPid == pid) recs.erase(recs.begin() + i); else ++i;
    }
    std::vector<CrashRecord> Load() override { return recs; }
};

enum class SlotState { Idle, Engaged, Refused, GoneEngaged };
enum class Outcome { None, Engaged, Released, Held, Refused, Mismatch, Error, RestorePending, Restored, Cleared };
inline const char* OutcomeText(Outcome o)
{
    static const char* t[] = { "none", "engaged", "released", "held", "refused", "mismatch", "error", "restore pending", "restored", "cleared" };
    return t[int(o)];
}

class GamingController {
public:
    static constexpr int64_t kHoldMs = 2000;
    struct Slot {
        std::string key, gdi;
        uint32_t id = 0;
        SlotState state = SlotState::Idle;
        OutputMode prior = OutputMode::Hdr10;   // restore target (what the engage call returned)
        int64_t lastChangeMs = INT64_MIN / 2;
        bool mismatch = false;                  // rule (g) tripped on the last engage
        uint64_t edid = 0;                      // parsed EDID hash last passed in (a change clears the mismatch)
    };

    GamingController(IGamingBackend& b, ICrashStore& s, uint32_t pid, uint64_t start = 0) : b_(b), s_(s), pid_(pid), start_(start) {}

    // wantGaming comes from Decide (route.wire == Hdr10PlusGaming). Releases are never held; only engages wait out
    // the flap hold.
    Outcome Apply(const std::string& key, const std::string& gdi, uint64_t edidHash, bool wantGaming, int64_t nowMs)
    {
        Slot& sl = SlotFor(key);
        sl.gdi = gdi;
        if (sl.mismatch && edidHash != sl.edid) sl.mismatch = false;   // another display behind the key
        sl.edid = edidHash;
        if (!wantGaming) return Release(sl, nowMs);
        if (sl.state == SlotState::Refused) return Outcome::Refused;   // kept until the display leaves or resume
        if (sl.state == SlotState::Engaged) return Outcome::None;
        if (sl.state == SlotState::GoneEngaged) return Outcome::RestorePending;
        if (nowMs - sl.lastChangeMs < kHoldMs) return Outcome::Held;
        uint32_t id = 0;
        if (b_.DisplayIdFor(gdi, id) != Status::Ok) return Outcome::Error;
        sl.id = id;
        OutputMode cur = OutputMode::Hdr10;
        if (b_.GetOutputMode(id, cur) != Status::Ok) return Outcome::Error;
        if (cur == OutputMode::Hdr10PlusGaming) {              // already Gaming, not by us: never record it as a restore target
            sl.state = SlotState::Refused; sl.lastChangeMs = nowMs;
            return Outcome::Refused;
        }
        if (!s_.Write({ key, gdi, cur, pid_, start_ })) { sl.lastChangeMs = nowMs; return Outcome::Error; }   // no crash record = no switch
        OutputMode m = OutputMode::Hdr10PlusGaming;
        const Status st = b_.SetOutputMode(id, m);
        if (st != Status::Ok) {
            s_.Clear(key, pid_);
            sl.lastChangeMs = nowMs;
            if (st == Status::ResourceInUse) { sl.state = SlotState::Refused; return Outcome::Refused; }
            return Outcome::Error;
        }
        // The mode the driver says was in effect. If the call hands back Gaming (or leaves the value unchanged) or any value
        // other than SDR/HDR10, fall back
        // to the mode read before the switch: Gaming never becomes a restore target.
        if (m != OutputMode::Sdr && m != OutputMode::Hdr10) m = cur;
        sl.prior = m;
        if (m != cur) s_.Write({ key, gdi, m, pid_, start_ });   // a failure keeps the first record (target = mode read before)
        sl.state = SlotState::Engaged; sl.lastChangeMs = nowMs; sl.mismatch = false;
        // rule (g): re-check after engaging; the read-back alone is never proof, so caps + EDID are read again too
        OutputMode back = OutputMode::Sdr; GpuHdrCaps caps;
        const bool ok = b_.GetOutputMode(id, back) == Status::Ok && back == OutputMode::Hdr10PlusGaming
            && b_.GetCaps(id, caps) == Status::Ok && caps.known && caps.hdr10plusGaming && IdsAgree(b_, id, edidHash);
        if (!ok) { Release(sl, nowMs); sl.mismatch = true; return Outcome::Mismatch; }
        return Outcome::Engaged;
    }

    // The display left while engaged: nothing is called on it; the restore target waits for its return.
    Outcome DisplayGone(const std::string& key)
    {
        Slot* sl = Find(key);
        if (!sl) return Outcome::None;
        sl->mismatch = false;
        if (sl->state == SlotState::Engaged) { sl->state = SlotState::GoneEngaged; return Outcome::RestorePending; }
        if (sl->state == SlotState::Refused) sl->state = SlotState::Idle;
        return Outcome::None;
    }
    // The display is back (id resolved afresh): restore only if it still reads Gaming.
    Outcome DisplayBack(const std::string& key, const std::string& gdi, int64_t nowMs)
    {
        Slot* sl = Find(key);
        if (!sl || sl->state != SlotState::GoneEngaged) return Outcome::None;
        sl->gdi = gdi;
        uint32_t id = 0; OutputMode cur = OutputMode::Sdr;
        if (b_.DisplayIdFor(gdi, id) != Status::Ok || b_.GetOutputMode(id, cur) != Status::Ok) return Outcome::RestorePending;
        sl->id = id;
        Outcome o = Outcome::Cleared;
        if (cur == OutputMode::Hdr10PlusGaming) {
            OutputMode m = sl->prior;
            if (b_.SetOutputMode(id, m) != Status::Ok) return Outcome::Error;
            o = Outcome::Restored;
        }
        s_.Clear(key, pid_);
        sl->state = SlotState::Idle; sl->lastChangeMs = nowMs;
        return o;
    }
    // Sleep / lock / driver reset: release everything engaged; displays that are gone keep their restore target.
    int Suspend(int64_t nowMs)
    {
        int n = 0;
        for (auto& sl : slots_) if (sl.state == SlotState::Engaged && Release(sl, nowMs) == Outcome::Released) ++n;
        return n;
    }
    // After resume nothing is engaged: every known display is decided again (returns their keys).
    std::vector<std::string> Resume()
    {
        std::vector<std::string> k;
        for (auto& sl : slots_) { if (sl.state == SlotState::Refused) sl.state = SlotState::Idle; sl.mismatch = false; k.push_back(sl.key); }
        return k;
    }
    int Stop(int64_t nowMs) { return Suspend(nowMs); }

    // Next player start: restore what a killed instance left behind. alive(pid) = that process still runs.
    int StartupRestore(const std::function<bool(uint32_t)>& alive)
    {
        return StartupRestoreBy([&](uint32_t p, uint64_t) { return alive(p); });
    }
    // Same with the recorded start time: alive(pid, start) is false for a reused pid (another creation time).
    int StartupRestoreBy(const std::function<bool(uint32_t, uint64_t)>& alive)
    {
        int restored = 0;
        for (const auto& r : s_.Load()) {
            const bool self = r.ownerPid == pid_ && r.ownerStart == start_;
            if (!self && alive(r.ownerPid, r.ownerStart)) continue;            // another live instance holds it
            uint32_t id = 0; OutputMode cur = OutputMode::Sdr;
            if (b_.DisplayIdFor(r.gdiName, id) != Status::Ok || b_.GetOutputMode(id, cur) != Status::Ok) continue;   // display absent: keep
            if (cur == OutputMode::Hdr10PlusGaming) {
                OutputMode m = r.prior;
                if (b_.SetOutputMode(id, m) != Status::Ok) continue;
                ++restored;
            }
            s_.Clear(r.key, r.ownerPid);
        }
        return restored;
    }

    Slot* Find(const std::string& key) { for (auto& s : slots_) if (s.key == key) return &s; return nullptr; }
    // Feeds the controller's knowledge back into Decide's input (row 12, rule g).
    DisplayState Annotate(DisplayState d, const std::string& key)
    {
        if (Slot* s = Find(key)) { d.gamingRefused = s->state == SlotState::Refused; d.postEngageMismatch = s->mismatch; }
        return d;
    }

private:
    Slot& SlotFor(const std::string& key)
    {
        if (Slot* s = Find(key)) return *s;
        slots_.push_back({}); slots_.back().key = key;
        return slots_.back();
    }
    Outcome Release(Slot& sl, int64_t nowMs)
    {
        if (sl.state == SlotState::Refused) return Outcome::None;   // never ours: no call; the refusal is kept
        if (sl.state != SlotState::Engaged) return sl.state == SlotState::GoneEngaged ? Outcome::RestorePending : Outcome::None;
        OutputMode m = sl.prior;
        if (b_.SetOutputMode(sl.id, m) != Status::Ok) return Outcome::Error;
        s_.Clear(sl.key, pid_);
        sl.state = SlotState::Idle; sl.lastChangeMs = nowMs;
        return Outcome::Released;
    }
    IGamingBackend& b_;
    ICrashStore& s_;
    uint32_t pid_;
    uint64_t start_;
    std::vector<Slot> slots_;
};

}  // namespace pm::hdr
