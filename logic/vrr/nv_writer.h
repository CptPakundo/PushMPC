// NVIDIA's driver profiles as a back end of the one switch (switch.h): policy.h's apply / restore / state walk and its elevated step,
// with the read-back and the words of the result. Pure: the sessions, the records and the elevated start are handed in.
#pragma once
#include <algorithm>
#include <memory>
#include "switch.h"

namespace pm::vrr {

class NvWriter : public Writer {
public:
    using Open = std::function<std::unique_ptr<NvDrsIo>()>;   // a fresh driver session (null: none)
    using Start = std::function<NvElevStart(NvElevOp, const std::wstring& exe)>;
    NvWriter(Open open, NvBackupStore& records, Start start) : m_open(std::move(open)), m_records(records), m_start(std::move(start)) {}

    // the program that asks is StateNv's host
    int State(const Programs& ps) override { const auto io = m_open(); return io && !ps.empty() ? StateNv(*io, Targets(ps), Asks(ps)) : -1; }
    Did On(const Programs& ps, bool mayAsk) override
    {
        Did d = Apply(ps);
        if (mayAsk && Remembered(d.gated)) { const std::wstring log = d.log; d = Allow(ps, d.gated); d.log = log + d.log; }   // the user's OK was given once
        return d;
    }
    Did Allow(const Programs& ps) override { const auto io = m_open(); return io ? Allow(ps, Gated(*io, ps)) : Did{ false, NvElevText(kElevNoDriver, NvElevOp::Apply) }; }
    Did Off() override
    {
        if (!Holds()) return { true, L"nothing to restore" };   // no driver session, no save
        if (!m_open()) return { false, L"NVAPI is not available: the backup is kept" };
        std::vector<std::wstring> kept; bool ok = false;
        const int rc = NvElevRestoreAll(m_open, m_records, m_start, kept, ok);
        std::wstring k;
        for (const auto& x : kept) k += (k.empty() ? L"" : L", ") + x;
        return { ok && rc == kElevOk, (rc == kElevOk ? L"" : NvElevText(rc, NvElevOp::Restore) + L" ")
                                          + (ok ? (k.empty() ? L"restored" : L"restored; left as they are now: " + k) : L"could not restore: the backup is kept") };
    }
    bool Holds() override { return !m_records.Keys().empty(); }

private:
    static std::wstring Asks(const Programs& ps) { for (const Program& p : ps) if (p.asks) return p.exe; return ps.empty() ? L"" : ps[0].exe; }
    static std::vector<NvTarget> Targets(const Programs& ps)
    {
        std::vector<std::wstring> exes; std::wstring own;
        for (const Program& p : ps) {
            if (p.own) own = p.path;
            if (std::none_of(exes.begin(), exes.end(), [&](const std::wstring& e) { return IEq(e, p.exe); })) exes.push_back(p.exe);
        }
        return NvTargetsFor(exes, own);
    }
    static int Of(NvDrsIo& io, void* prof, uint32_t id) { NvRead r; return prof && io.Read(prof, id, r) && r.own ? int(r.value) : -1; }
    // the user's OK is remembered: every gated player already has a record holding the gate (no need to ask again)
    bool Remembered(const std::vector<std::wstring>& gated)
    {
        const auto held = NvElevatedRestores(m_records);
        return !gated.empty() && std::all_of(gated.begin(), gated.end(), [&](const std::wstring& e) { return std::any_of(held.begin(), held.end(), [&](const std::wstring& h) { return IEq(h, e); }); });
    }
    static std::vector<std::wstring> Gated(NvDrsIo& io, const Programs& ps)
    {
        std::vector<std::wstring> g;
        for (const NvTarget& t : Targets(ps)) { NvProfileFacts f; uint32_t n = 0; if (void* prof = io.Find(t.p->exe); prof && NvFacts(io, prof, f, n) && NvGatedPlan(t.p->exe, f)) g.push_back(t.p->exe); }
        return g;
    }
    // one elevated step, the asking player first; players sharing its NVIDIA profile read NotGated after it, so the first other
    // result ends the run (one click = one Windows prompt). Ok -> the normal apply again (2 / 2)
    Did Allow(const Programs& ps, std::vector<std::wstring> gated)
    {
        std::stable_partition(gated.begin(), gated.end(), [h = Asks(ps)](const std::wstring& e) { return IEq(e, h); });
        int rc = kElevNotGated; Did d;
        for (const auto& exe : gated) if ((rc = NvElevApply(m_open, m_records, exe, m_start)) != kElevNotGated) break;
        if (rc == kElevOk) d.log = Apply(ps).log;
        d.ok = rc == kElevOk || rc == kElevNotGated; d.say = NvElevText(rc, NvElevOp::Apply);
        return d;
    }
    Did Apply(const Programs& ps)
    {
        Did d; NvApplyResult r; int mode = -1, request = -1;
        std::wstring result, skipped, done;
        if (const auto io = m_open(); !io) return { false, L"NVAPI is not available, or the driver settings could not be read" };
        else {
            mode = Of(*io, io->Global(), kNvVrrModeId); request = Of(*io, io->Global(), kNvVrrRequestId);
            r = ApplyNv(*io, m_records, Targets(ps));
        }
        d.gated = r.gated;
        for (const auto& e : r.errors) result += e + L"; ";
        for (const auto& n : r.notes) skipped += n + L"; ";
        d.log = L"global before " + std::to_wstring(mode) + L" / " + std::to_wstring(request) + L"; written " + std::to_wstring(r.written.size()) + L" covered " + std::to_wstring(r.covered.size())
              + L"; save " + (r.written.empty() ? L"not needed" : r.saved ? L"ok" : L"FAILED") + L"; ";
        if (!r.written.empty() && !r.saved) { r.written.clear(); r.covered.clear(); }
        if (!r.written.empty()) {   // read back in a new session: the players' values and the global profile
            if (const auto io = m_open(); !io) result += L"the result could not be read back; ";
            else {
                const int gm = Of(*io, io->Global(), kNvVrrModeId), gr = Of(*io, io->Global(), kNvVrrRequestId);
                std::vector<std::wstring> all = r.written; all.insert(all.end(), r.covered.begin(), r.covered.end());
                for (size_t i = 0; i < all.size(); ++i) {
                    void* prof = io->Find(all[i]);
                    result += VerifyNote(all[i], Of(*io, prof, kNvVrrModeId), Of(*io, prof, kNvVrrRequestId), mode, request, i ? mode : gm, i ? request : gr);   // the global check once
                    d.log += all[i] + L" G-SYNC override " + std::to_wstring(Of(*io, prof, kNvVrrAppOverrideId)) + L"; ";
                    done += (i ? L", " : L"") + all[i];
                }
                d.log += L"global after " + std::to_wstring(gm) + L" / " + std::to_wstring(gr) + L"; ";
            }
        }
        d.ok = result.empty();
        if (!skipped.empty()) skipped = L"left alone: " + skipped;
        d.say = !result.empty() ? result + skipped : done.empty() ? skipped.empty() ? L"nothing to change" : skipped
              : L"G-SYNC is on for " + done + L" (windowed and full screen); restart the player to use it" + (skipped.empty() ? L"" : L". ") + skipped;
        return d;
    }
    Open m_open; NvBackupStore& m_records; Start m_start;
};

}  // namespace pm::vrr
