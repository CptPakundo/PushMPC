// HDR10+ Gaming while a title plays: the loop between the screens, the player's window, the title and the controller (gaming.h). One per
// player, inside its screen host (platform/display/hdr_host.h), which brings the watcher's events. Pure: the driver, the records, the
// setting and the clock come in, so the contract runs whole evenings on a fake driver (tests/contract/hdr.cpp).
//   What may go out is decided by Decide (tier.h) alone, asked again after every change: the screens, a title that starts or ends, the
//   window on another screen. Title and window have settled before it hears of them (logic/display/settle.h): neither a seek nor a window
//   that is dragged across a screen may blank the picture. One screen at a time: the old one is given back before the new one.
//   Sleep, and the player's end: given back at once. A killed player: its helper (platform/os/keeper.h), else the next start, or the
//   screen's return, puts the mode back.
//   A cloned screen has no name of its own in the driver: never switched.
#pragma once
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include "gaming.h"
#include "watch.h"

namespace pm::hdr {

struct TierScreen { TierRecord record; std::string gdi; display::DisplayFacts facts; };   // gdi: its source's name, \\.\DISPLAYn

inline Connector ConnectorOf(display::Transport t)
{
    using T = display::Transport;
    return t == T::Hdmi ? Connector::Hdmi : t == T::Dp || t == T::DpMst || t == T::UsbTunnel ? Connector::DisplayPort : t == T::Internal ? Connector::Internal : Connector::Unknown;
}

class TierHost {
public:
    struct Os {
        std::shared_ptr<IGamingBackend> gpu; std::shared_ptr<ICrashStore> records;
        uint32_t pid = 0; uint64_t start = 0;                    // this player, as its records name it
        std::function<bool(uint32_t, uint64_t)> alive;
        std::function<Policy()> policy;                          // the setting, read at every decision (Policy::gpu is filled per screen here)
    };
    using Log = std::function<void(const std::string&)>;
    TierHost(Os os, Log log) : m_os(std::move(os)), m_log(std::move(log)), m_ctl(*m_os.gpu, *m_os.records, m_os.pid, m_os.start) {}

    // ---- all on one thread (the watcher's); true = not done yet: asked again when things have settled ----
    bool Screens(std::vector<TierScreen> now, int64_t ms)
    {
        if (!std::exchange(m_looked, true)) m_os.records->Prune();
        std::swap(m_screens, now);
        for (const auto& o : now) if (!Find(o.record.key)) Say(o.record.key, m_ctl.DisplayGone(o.record.key));
        for (const auto& s : m_screens) Say(s.record.key, m_ctl.DisplayBack(s.record.key, s.gdi, ms));
        GiveBackLeftovers();
        return Settle(ms);
    }
    // title: none = nothing plays; on: the key of the screen its window is on. Both as they have settled
    bool Now(std::optional<TitleTier> title, const std::string& on, int64_t ms)
    {
        if (!m_title && title) m_ctl.NewTitle();
        m_title = title; m_on = on;
        return Settle(ms);
    }
    void Sleep(int64_t ms) { m_asleep = true; m_ctl.Suspend(ms); }
    void Wake() { m_asleep = false; m_ctl.Resume(); }   // decided again once it has settled
    void Close(int64_t ms) { m_asleep = true; m_ctl.Stop(ms); }
    // the watcher's log line for a screen: what goes out to it, and why (no title: as for an HDR10 one)
    std::string RouteNote(const TierRecord& r)
    {
        const TierScreen* s = Find(r.key);
        return s ? RouteText(RouteOf(*s, m_title.value_or(TitleTier::Hdr10), m_os.policy())) : std::string();
    }
    // ---- any thread ----
    // Why this title goes out to this screen as it does, for the status box; none: no title, or a screen that advertises no HDR10+
    std::optional<Reason> Why() const { std::lock_guard<std::mutex> lk(m_lock); return m_why; }
    DolbyOut Dolby() const { std::lock_guard<std::mutex> lk(m_lock); return m_dolby; }   // and Dolby Vision, the same way

private:
    const TierScreen* Find(const std::string& key) const { for (const auto& s : m_screens) if (s.record.key == key) return &s; return nullptr; }
    void Say(const std::string& key, Outcome o) { if (o != Outcome::None) m_log("HDR10+ Gaming: display " + key + " " + OutcomeText(o)); }
    Route RouteOf(const TierScreen& s, TitleTier title, Policy p)
    {
        DisplayState d; d.edid = s.record.edid; d.windowsHdr = s.record.windowsHdr; d.sent = s.record.sent; d.connector = ConnectorOf(s.facts.transport);
        uint32_t id = 0; p.gpu = GpuVendor::Unknown;
        if (m_os.gpu->Available() && m_os.gpu->DisplayIdFor(s.gdi, id) == Status::Ok) {
            p.gpu = GpuVendor::Nvidia;
            m_os.gpu->GetCaps(id, d.caps);
            d.idsAgree = s.facts.mirrorGroup.empty() && IdsAgree(*m_os.gpu, id, s.record.edid.hash);
        }
        return Decide(title, m_ctl.Annotate(d, s.record.key), p);
    }
    void GiveBackLeftovers()
    {
        if (const int n = m_ctl.StartupRestoreBy(m_os.alive, [&](const std::string& k) { const TierScreen* s = Find(k); return s ? s->gdi : std::string(); }))
            m_log("HDR10+ Gaming: " + std::to_string(n) + " screen(s) a player left in it put back");
    }
    bool Settle(int64_t ms)
    {
        if (m_asleep) return false;
        const Policy p = m_os.policy();
        const TierScreen* on = m_title ? Find(m_on) : nullptr;
        const bool take = on && RouteOf(*on, *m_title, p).wire == Wire::Hdr10PlusGaming;
        bool again = false;   // held by the 2 s rule, or a screen not given back: asked again when it has settled
        auto apply = [&](const TierScreen& s, bool want) {
            const Outcome o = m_ctl.Apply(s.record.key, s.gdi, s.record.edid.hash, want, ms);
            Say(s.record.key, o); again |= o == Outcome::Held || (o == Outcome::Error && !want);
            if (o == Outcome::Engaged) m_log(std::string("HDR10+ Gaming: ") + (m_os.records->kept ? "a helper waits for this player's end, to give the screen back" : "no helper runs: after a kill only the next player start gives the screen back")); };
        for (const auto& s : m_screens) if (&s != on || !take) apply(s, false);
        if (take) {
            const auto* ours = m_ctl.Find(on->record.key);
            if (!ours || ours->state == SlotState::Idle) GiveBackLeftovers();   // a player that has ended since: its mode is no other program's
            apply(*on, true);
        }
        const Route out = on ? RouteOf(*on, *m_title, p) : Route{};
        std::lock_guard<std::mutex> lk(m_lock);
        m_why = on && on->record.edid.hdr10plus ? std::optional<Reason>(out.reason) : std::nullopt; m_dolby = out.dolby;
        return again;
    }

    Os m_os; Log m_log;
    GamingController m_ctl;
    std::vector<TierScreen> m_screens;
    std::optional<TitleTier> m_title; std::string m_on;   // as last decided on: the title, its window's screen by its record's key
    bool m_asleep = false, m_looked = false;
    mutable std::mutex m_lock; std::optional<Reason> m_why; DolbyOut m_dolby = DolbyOut::NotAsked;
};

}  // namespace pm::hdr
