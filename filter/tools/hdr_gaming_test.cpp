// hdr_gaming_test: the HDR tier Gaming adapter (logic/hdr/gaming.h + platform). Fake part (CPU only, injected
// time): every engage/release transition against a scripted fake driver that models one override owner at a time.
// --dry-run: read-only on the real GPU: per active display the connector, the driver's display id, its HDR caps, the
// current output mode and the EDID the GPU sees vs the one Windows holds. The real backend cannot switch modes (its
// switch call is not even resolved in this build) and the dry run never constructs a controller.
// Built with PM_NVAPI_SDK (local only), the layout mirrors are checked against the official SDK header.
// Exit code 0 = all passed.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define _CRT_SECURE_NO_WARNINGS
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../../platform/display/hdr_gaming.h"
#include "../../platform/gpu/nvidia/hdr_gaming.h"
#include "../../platform/display/hdr_watch.h"
#ifdef PM_NVAPI_SDK
#include <nvapi.h>
#endif

using namespace pm::hdr;
static int g_fail = 0, g_pass = 0;
static void Check(bool ok, const std::string& what)
{
    (ok ? g_pass : g_fail)++;
    std::printf("  %-78s [%s]\n", what.c_str(), ok ? "PASS" : "FAIL");
}

// One driver shared by every "instance"; each instance talks to it through its own view (owner tag).
struct FakeDriver {
    struct Disp { uint32_t id; GpuHdrCaps caps; OutputMode os = OutputMode::Hdr10; OutputMode mode = OutputMode::Hdr10; uint32_t owner = 0; uint64_t edid = 0x1111; bool present = true; };
    std::map<std::string, Disp> d;     // by GDI name
    std::vector<std::string> log;      // every call, in order
    int sets = 0;
    bool readBackLies = false;         // post-engage read-back says HDR10 (rule g)
    bool setLeavesValue = false;       // the switch call does not hand back the previous mode (leaves the in value)
    int handBack = -1;                 // >= 0: the switch call hands back this raw value
    Disp* ById(uint32_t id) { for (auto& [n, x] : d) if (x.id == id && x.present) return &x; return nullptr; }
};
struct FakeView : IGamingBackend {
    FakeDriver& f; uint32_t owner;
    FakeView(FakeDriver& fd, uint32_t o) : f(fd), owner(o) {}
    bool Available() override { return true; }
    Status DisplayIdFor(const std::string& g, uint32_t& id) override
    {
        f.log.push_back("id " + g);
        auto it = f.d.find(g);
        if (it == f.d.end() || !it->second.present) return Status::NotFound;
        id = it->second.id; return Status::Ok;
    }
    Status GetCaps(uint32_t id, GpuHdrCaps& c) override { auto* x = f.ById(id); if (!x) return Status::NotFound; c = x->caps; return Status::Ok; }
    Status GetOutputMode(uint32_t id, OutputMode& m) override
    {
        f.log.push_back("get " + std::to_string(id));
        auto* x = f.ById(id); if (!x) return Status::NotFound;
        m = (f.readBackLies && x->mode == OutputMode::Hdr10PlusGaming) ? OutputMode::Hdr10 : x->mode; return Status::Ok;
    }
    Status SetOutputMode(uint32_t id, OutputMode& m) override
    {
        ++f.sets; f.log.push_back("set " + std::to_string(id) + " " + std::to_string(int(m)));
        auto* x = f.ById(id); if (!x) return Status::NotFound;
        if (x->owner && x->owner != owner) return Status::ResourceInUse;
        const OutputMode before = x->mode;
        x->mode = m; x->owner = (m == x->os) ? 0 : owner;
        if (!f.setLeavesValue) m = before;
        if (f.handBack >= 0) m = OutputMode(f.handBack);
        return Status::Ok;
    }
    Status GetEdidHash(uint32_t id, uint64_t& h) override { auto* x = f.ById(id); if (!x) return Status::NotFound; h = x->edid; return Status::Ok; }
};
static GpuHdrCaps GamingCaps() { GpuHdrCaps c; c.known = true; c.hdr10plus = true; c.hdr10plusGaming = true; return c; }
static FakeDriver OneTv()
{
    FakeDriver f; f.d["\\\\.\\DISPLAY1"] = { 7, GamingCaps() };
    return f;
}
static const std::string K = "0000000000001234:1", G = "\\\\.\\DISPLAY1";
static int Count(const std::vector<std::string>& v, const char* p) { int n = 0; for (auto& s : v) n += s.rfind(p, 0) == 0; return n; }

static void Fake()
{
    std::printf("identity: engage then release\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 100); MemoryCrashStore s; GamingController c(v, s, 100);
        Check(c.Apply(K, G, 0x1111, true, 0) == Outcome::Engaged, "engage on a Gaming-capable display: engaged");
        Check(f.d[G].mode == OutputMode::Hdr10PlusGaming && f.d[G].owner == 100, "driver now in HDR10+ Gaming, owned by us");
        Check(c.Find(K)->prior == OutputMode::Hdr10, "restore target = the mode the switch call returned (HDR10)");
        Check(s.recs.size() == 1 && s.recs[0].prior == OutputMode::Hdr10 && s.recs[0].ownerPid == 100, "crash record held while engaged (prior HDR10, owner)");
        Check(c.Apply(K, G, 0x1111, true, 500) == Outcome::None && f.sets == 1, "engage again while engaged: no call");
        Check(c.Apply(K, G, 0x1111, false, 600) == Outcome::Released, "release: released");
        Check(f.d[G].mode == OutputMode::Hdr10 && f.d[G].owner == 0, "driver back to exactly HDR10, override freed");
        Check(s.recs.empty(), "crash record cleared on release");
        const std::vector<std::string> want = { "id " + G, "get 7", "set 7 2", "get 7", "set 7 1" };
        Check(f.log == want, "call sequence: id, get, set Gaming, re-check get, set back");
    }
    std::printf("crash record written before the switch\n");
    {
        FakeDriver f = OneTv(); MemoryCrashStore s;
        struct Spy : FakeView { MemoryCrashStore& s; bool seen = false; Spy(FakeDriver& f, MemoryCrashStore& s) : FakeView(f, 1), s(s) {}
            Status SetOutputMode(uint32_t id, OutputMode& m) override { if (m == OutputMode::Hdr10PlusGaming) seen = !s.recs.empty(); return FakeView::SetOutputMode(id, m); } } v(f, s);
        GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 0);
        Check(v.seen, "a record existed when the Gaming switch was called");
    }
    std::printf("prior mode comes from the switch call, not the earlier read\n");
    {
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Sdr; f.d[G].os = OutputMode::Sdr;
        FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 0);
        Check(c.Find(K)->prior == OutputMode::Sdr && s.recs[0].prior == OutputMode::Sdr, "SDR before -> restore target SDR");
        c.Apply(K, G, 0x1111, false, 100);
        Check(f.d[G].mode == OutputMode::Sdr, "released back to SDR");
    }
    std::printf("two instances: the second gets RESOURCE_IN_USE (row 12)\n");
    {
        FakeDriver f = OneTv(); FakeView v1(f, 1), v2(f, 2); MemoryCrashStore s; GamingController a(v1, s, 1), b(v2, s, 2);
        Check(a.Apply(K, G, 0x1111, true, 0) == Outcome::Engaged, "instance 1 engages");
        Check(b.Apply(K, G, 0x1111, true, 0) == Outcome::Refused, "instance 2: refused");
        Check(b.Find(K)->state == SlotState::Refused, "instance 2 slot: refused");
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p; p.gamingGatesPassed = true;
        Check(Decide(TitleTier::Hdr10Plus, b.Annotate(ds, K), p).reason == Reason::GamingRefused, "Decide on instance 2 -> GamingRefused (row 12)");
        Check(Decide(TitleTier::Hdr10Plus, a.Annotate(ds, K), p).wire == Wire::Hdr10PlusGaming, "Decide on instance 1 -> still Gaming");
        Check(s.recs.size() == 1 && s.recs[0].ownerPid == 1, "only instance 1's crash record remains");
        const int setsBefore = f.sets;
        Check(b.Apply(K, G, 0x1111, false, 100) == Outcome::None && b.Stop(200) == 0, "instance 2 release + stop: nothing to undo");
        Check(f.sets == setsBefore && f.d[G].mode == OutputMode::Hdr10PlusGaming, "instance 2 made no switch call; instance 1 still engaged");
        a.Stop(300);
        Check(f.d[G].mode == OutputMode::Hdr10 && s.recs.empty(), "instance 1 stop: HDR10 back, record cleared");
    }
    std::printf("flap hold (2 s) delays engages only\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 10000);
        Check(c.Apply(K, G, 0x1111, false, 10500) == Outcome::Released, "release 0.5 s after engage: not held");
        Check(c.Apply(K, G, 0x1111, true, 11000) == Outcome::Held, "re-engage 0.5 s after release: held");
        Check(c.Apply(K, G, 0x1111, true, 12400) == Outcome::Held, "re-engage 1.9 s after release: held");
        Check(c.Apply(K, G, 0x1111, true, 12500) == Outcome::Engaged, "re-engage 2.0 s after release: engaged");
        Check(f.sets == 3, "3 switch calls in total (engage, release, engage)");
    }
    std::printf("post-engage re-check (rule g)\n");
    {
        FakeDriver f = OneTv(); f.readBackLies = true; FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        Check(c.Apply(K, G, 0x1111, true, 0) == Outcome::Mismatch, "read-back not Gaming: mismatch");
        Check(f.d[G].mode == OutputMode::Hdr10 && s.recs.empty() && c.Find(K)->state == SlotState::Idle, "switched back at once, record cleared, idle");
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p; p.gamingGatesPassed = true;
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::CapsDisagree, "Decide after the mismatch -> CapsDisagree");
    }
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        Check(c.Apply(K, G, 0x2222, true, 0) == Outcome::Mismatch && f.d[G].mode == OutputMode::Hdr10, "EDID the GPU sees != parsed EDID: mismatch, released");
        Check(!IdsAgree(v, 99, 0x1111), "ids cross-check: unknown display id -> disagree");
        Check(IdsAgree(v, 7, 0x1111) && !IdsAgree(v, 7, 0x1112), "ids cross-check: same hash agrees, other hash disagrees");
    }
    std::printf("display gone while engaged, then back\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 0);
        f.d[G].present = false; const int sets = f.sets;
        Check(c.DisplayGone(K) == Outcome::RestorePending, "gone: restore pending");
        Check(c.Apply(K, G, 0x1111, false, 100) == Outcome::RestorePending && c.Stop(200) == 0 && f.sets == sets, "no call to a missing display (release/stop)");
        Check(s.recs.size() == 1, "crash record kept while gone");
        f.d[G].present = true; f.d[G].id = 9;          // comes back with a new display id
        Check(c.DisplayBack(K, G, 3000) == Outcome::Restored, "back, still Gaming: restored");
        Check(f.log.back() == "set 9 1" && f.d[G].mode == OutputMode::Hdr10 && s.recs.empty(), "restored on the fresh id to HDR10, record cleared");
    }
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 0);
        c.DisplayGone(K); f.d[G].mode = OutputMode::Hdr10; f.d[G].owner = 0;   // the driver dropped it by itself
        const int sets = f.sets;
        Check(c.DisplayBack(K, G, 3000) == Outcome::Cleared && f.sets == sets && s.recs.empty(), "back, no longer Gaming: record cleared, no call");
    }
    std::printf("suspend / resume\n");
    {
        FakeDriver f = OneTv(); f.d["\\\\.\\DISPLAY2"] = { 8, GamingCaps() };
        FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 0); c.Apply("k2", "\\\\.\\DISPLAY2", 0x1111, true, 0);
        Check(c.Suspend(100) == 2 && f.d[G].mode == OutputMode::Hdr10 && f.d["\\\\.\\DISPLAY2"].mode == OutputMode::Hdr10, "suspend releases both displays");
        Check(s.recs.empty(), "no crash records after suspend");
        Check(c.Resume().size() == 2 && c.Find(K)->state == SlotState::Idle, "resume: both displays re-decided, nothing engaged");
    }
    std::printf("startup restore from crash records\n");
    {
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Hdr10PlusGaming; f.d[G].owner = 55;   // killed instance 55 left it on
        FakeView v(f, 1); MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55 });
        f.d[G].owner = 0;   // the override died with the process; the mode stayed
        GamingController c(v, s, 1);
        Check(c.StartupRestore([](uint32_t) { return false; }) == 1 && f.d[G].mode == OutputMode::Hdr10 && s.recs.empty(), "dead owner, still Gaming: restored to HDR10, cleared");
    }
    {
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Hdr10PlusGaming; f.d[G].owner = 55;
        FakeView v(f, 1); MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55 });
        GamingController c(v, s, 1);
        Check(c.StartupRestore([](uint32_t p) { return p == 55; }) == 0 && f.sets == 0 && s.recs.size() == 1, "live owner (other instance): left alone, no call");
    }
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55 });
        GamingController c(v, s, 1);
        Check(c.StartupRestore([](uint32_t) { return false; }) == 0 && f.sets == 0 && s.recs.empty(), "dead owner, no longer Gaming: cleared, no call");
    }
    {
        FakeDriver f = OneTv(); f.d[G].present = false; FakeView v(f, 1); MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55 });
        GamingController c(v, s, 1);
        Check(c.StartupRestore([](uint32_t) { return false; }) == 0 && s.recs.size() == 1, "dead owner, display absent: record kept for later");
    }
    std::printf("driven by Decide: the gate keeps Gaming off\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p;   // defaults: gates G3-G8 not passed
        for (TitleTier t : { TitleTier::Sdr, TitleTier::Hlg, TitleTier::Hdr10, TitleTier::Hdr10Plus, TitleTier::DolbyVision }) {
            const Route r = Decide(t, c.Annotate(ds, K), p);
            c.Apply(K, G, 0x1111, r.wire == Wire::Hdr10PlusGaming, 0);
        }
        Check(f.sets == 0 && Count(f.log, "set") == 0, "default policy, Gaming-capable TV, every title: 0 switch calls");
        p.gamingGatesPassed = true;
        Check(c.Apply(K, G, 0x1111, Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).wire == Wire::Hdr10PlusGaming, 0) == Outcome::Engaged, "gates passed + HDR10+ title: engaged");
        ds.windowsHdr = false;   // Windows HDR turned off while engaged
        Check(c.Apply(K, G, 0x1111, Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).wire == Wire::Hdr10PlusGaming, 100) == Outcome::Released, "Windows HDR off while engaged: released at once");
    }
    std::printf("gap: a refusal is kept across releases (no retry loop)\n");
    {
        FakeDriver f = OneTv(); f.d[G].owner = 55;   // another app holds an override (in HDR10)
        FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p; p.gamingGatesPassed = true;
        for (int64_t t = 0; t <= 10000; t += 1000)
            c.Apply(K, G, 0x1111, Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).wire == Wire::Hdr10PlusGaming, t);
        Check(f.sets == 1, "Decide-driven loop over 10 s: exactly one switch call (the refused one)");
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::GamingRefused && s.recs.empty(), "still refused after 10 s of releases; no record");
        Check(c.Apply(K, G, 0x1111, true, 20000) == Outcome::Refused && f.sets == 1, "direct engage on a refused slot: refused, no call");
        c.Resume();
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason != Reason::GamingRefused, "resume clears the refusal");
        c.Apply(K, G, 0x1111, true, 30000);
        c.DisplayGone(K);
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason != Reason::GamingRefused, "display gone clears the refusal");
    }
    std::printf("gap: when the mismatch flag clears\n");
    {
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p; p.gamingGatesPassed = true;
        FakeDriver f = OneTv(); f.readBackLies = true; FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        for (int64_t t = 0; t <= 10000; t += 1000)
            c.Apply(K, G, 0x1111, Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).wire == Wire::Hdr10PlusGaming, t);
        Check(f.sets == 2 && Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::CapsDisagree, "mismatch held over 10 s: one engage + one switch back, no retry");
        c.Resume();
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason != Reason::CapsDisagree, "resume clears the mismatch");
        c.Apply(K, G, 0x1111, true, 20000);
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::CapsDisagree, "mismatch again on the next engage");
        c.DisplayGone(K);
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason != Reason::CapsDisagree, "display gone clears the mismatch");
        c.Apply(K, G, 0x1111, true, 30000);
        c.Apply(K, G, 0x1111, false, 31000);
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::CapsDisagree, "release with the same parsed EDID keeps the mismatch");
        c.Apply(K, G, 0x3333, false, 32000);
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason != Reason::CapsDisagree, "a new parsed EDID clears the mismatch");
    }
    std::printf("gap: the display already reads HDR10+ Gaming before our switch\n");
    {
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Hdr10PlusGaming;   // set by the user or another app, not by us
        FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p; p.gamingGatesPassed = true;
        c.Apply(K, G, 0x1111, true, 0);
        Check(f.sets == 0 && s.recs.empty(), "no switch call, no crash record (Gaming never recorded as a restore target)");
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::GamingRefused, "reported like a refusal (not ours)");
        c.Apply(K, G, 0x1111, false, 100); c.Stop(200);
        Check(f.sets == 0 && f.d[G].mode == OutputMode::Hdr10PlusGaming, "release + stop: no call, the display keeps its mode");
    }
    std::printf("errors\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        Check(c.Apply(K, "\\\\.\\DISPLAY5", 0x1111, true, 0) == Outcome::Error && f.sets == 0 && s.recs.empty(), "unknown display: error, no call, no record");
    }
}

// R3c: restore-target safety, failed crash record, start time, file store, liveness.
static std::wstring g_root;   // test store root: next to the exe (the notes bin), never the default root
static void WipeRoot()
{
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((g_root + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((g_root + L"\\" + fd.cFileName).c_str()); } while (FindNextFileW(h, &fd));
    FindClose(h);
}
static int CountFiles(const wchar_t* pat)
{
    int n = 0; WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((g_root + L"\\" + pat).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do n += !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY); while (FindNextFileW(h, &fd));
    FindClose(h); return n;
}
static void PutFile(const std::wstring& name, const std::string& body)
{
    HANDLE h = CreateFileW((g_root + L"\\" + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n = 0; if (h != INVALID_HANDLE_VALUE) { WriteFile(h, body.data(), DWORD(body.size()), &n, nullptr); CloseHandle(h); }
}
static void R3c()
{
    std::printf("restore target when the switch call hands back nothing\n");
    {
        FakeDriver f = OneTv(); f.setLeavesValue = true; FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        const bool eng = c.Apply(K, G, 0x1111, true, 0) == Outcome::Engaged;
        Check(eng && s.recs.size() == 1 && s.recs[0].prior == OutputMode::Hdr10 && c.Find(K)->prior == OutputMode::Hdr10, "driver leaves the value: restore target = mode read before (HDR10)");
        c.Apply(K, G, 0x1111, false, 100);
        Check(f.d[G].mode == OutputMode::Hdr10 && s.recs.empty(), "driver leaves the value: release restores HDR10, record cleared");
    }
    {
        FakeDriver f = OneTv(); f.handBack = 7; FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        const bool eng = c.Apply(K, G, 0x1111, true, 0) == Outcome::Engaged;
        Check(eng && s.recs.size() == 1 && s.recs[0].prior == OutputMode::Hdr10 && c.Find(K)->prior == OutputMode::Hdr10, "driver hands back an unknown value: restore target = mode read before");
    }
    std::printf("crash record cannot be stored\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; s.failWrites = true; GamingController c(v, s, 1);
        Check(c.Apply(K, G, 0x1111, true, 0) == Outcome::Error && f.sets == 0 && f.d[G].mode == OutputMode::Hdr10, "record write fails: error, no switch call");
    }
    std::printf("owner start time\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1, 12345);
        c.Apply(K, G, 0x1111, true, 0);
        Check(s.recs.size() == 1 && s.recs[0].ownerStart == 12345, "engage: the record carries the controller's start time");
    }
    {
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Hdr10PlusGaming; FakeView v(f, 1);
        MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55, 777 }); GamingController c(v, s, 1, 12345);
        // pid 55 runs, but it is another process (start 888): the record's owner is dead
        Check(c.StartupRestoreBy([](uint32_t p, uint64_t st) { return p == 55 && st == 888; }) == 1 && f.d[G].mode == OutputMode::Hdr10 && s.recs.empty(), "reused pid (other start time): owner dead, restored");
    }
    std::printf("liveness (this process, no spawning)\n");
    {
        const uint32_t me = GetCurrentProcessId(); const uint64_t st = OwnStartTime();
        Check(st != 0 && ProcessAlive(me, st), "own pid + right start time: alive");
        Check(!ProcessAlive(me, st + 1), "own pid + wrong start time: dead (pid reuse)");
        Check(ProcessAlive(me, 0), "own pid, start unknown: alive (pid-only)");
        uint32_t gone = 0;
        for (uint32_t p = 0x3ffffffcu; p > 0x3fff0000u && !gone; p -= 4) {
            HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p);
            if (!h && GetLastError() == ERROR_INVALID_PARAMETER) gone = p; else if (h) CloseHandle(h);
        }
        Check(gone && !ProcessAlive(gone, 0) && !ProcessAlive(gone, st), "nonexistent pid: dead");
        Check(!ProcessAliveFrom(nullptr, 0) && !ProcessAliveFrom(nullptr, st), "process cannot be opened (gone or access denied): dead");
        HANDLE h4 = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, 4);
        const DWORD e4 = h4 ? 0 : GetLastError();
        if (h4) CloseHandle(h4);
        if (e4 == ERROR_ACCESS_DENIED) Check(!ProcessAlive(4, 0), "real access denied (pid 4): dead");
        else std::printf("  note: pid 4 opened or failed with %lu, not access denied: real denial row not measured\n", e4);
    }
    std::printf("file crash store (test root only)\n");
    {
        wchar_t lad[MAX_PATH] = {}; const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", lad, MAX_PATH);
        const std::wstring l(lad, n < MAX_PATH ? n : 0);
        const bool rootOk = !g_root.empty() && l.size() > 3 && _wcsnicmp(g_root.c_str(), l.c_str(), l.size()) != 0;
        Check(rootOk, "test root is not under LOCALAPPDATA");
        if (!rootOk) { g_root.clear(); return; }   // never write anywhere near the user's data
        Check(!FileCrashStore(L"").Write({ K, G, OutputMode::Hdr10, 1, 0 }), "empty root: write refused (no record = no switch)");
        CreateDirectoryW(g_root.c_str(), nullptr); WipeRoot();
        FileCrashStore fs(g_root);
        const CrashRecord r0{ K, G, OutputMode::Hdr10, 4242, 77 };
        const bool w = fs.Write(r0);
        auto ld = fs.Load();
        Check(w && ld.size() == 1 && ld[0].key == K && ld[0].gdiName == G && ld[0].prior == OutputMode::Hdr10 && ld[0].ownerPid == 4242 && ld[0].ownerStart == 77, "write + load: every field round-trips");
        const std::wstring nm = fs.NameFor(K, 4242);
        Check(nm.find(L':') == std::wstring::npos && CountFiles(nm.c_str()) == 1 && CountFiles(L"*.tmp") == 0, "file name from key hash + pid (no ':'), no temp file left");
        fs.Write({ K, G, OutputMode::Sdr, 4242, 77 });
        ld = fs.Load();
        Check(ld.size() == 1 && ld[0].prior == OutputMode::Sdr, "rewrite of the same key + owner replaces the record");
        fs.Clear(K, 4242);
        Check(fs.Load().empty() && CountFiles(L"*") == 0, "clear removes the file");
        fs.Write(r0);
        PutFile(L"garbage.rec", "not a record");
        PutFile(fs.NameFor("other:2", 9), "pmhdr1\nother:2\n");                                   // truncated
        PutFile(fs.NameFor("gm:3", 9), "pmhdr1\ngm:3\n\\\\.\\DISPLAY2\n2\n9\n0\n");                // restore target Gaming
        PutFile(L"0000000000000000_9.rec", "pmhdr1\nmis:4\n\\\\.\\DISPLAY2\n1\n9\n0\n");           // name does not match body
        PutFile(nm + L".1.tmp", "pmhdr1\n");                                                       // stray temp file
        ld = fs.Load();
        Check(ld.size() == 1 && ld[0].ownerPid == 4242, "load skips garbage, truncated, Gaming target, wrong name, temp files");
        WipeRoot();
    }
    std::printf("kill while engaged: restore from disk\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); FileCrashStore fs(g_root);
        const uint32_t me = GetCurrentProcessId(); const uint64_t st = OwnStartTime();
        {
            GamingController a(v, fs, me, st);
            a.Apply(K, G, 0x1111, true, 0);   // then "killed": no release
        }
        auto ld = fs.Load();
        Check(f.d[G].mode == OutputMode::Hdr10PlusGaming && ld.size() == 1 && ld[0].prior == OutputMode::Hdr10 && ld[0].ownerStart == st, "engaged: record on disk with HDR10 target and the owner's start time");
        f.d[G].owner = 0;
        GamingController b(v, fs, 99, 1);
        Check(b.StartupRestoreBy(ProcessAlive) == 0 && f.d[G].mode == OutputMode::Hdr10PlusGaming && fs.Load().size() == 1, "owner still alive (this process): left alone");
        GamingController c(v, fs, 98, 2);
        Check(c.StartupRestoreBy([](uint32_t, uint64_t) { return false; }) == 1 && f.d[G].mode == OutputMode::Hdr10 && fs.Load().empty(), "owner dead: restored to HDR10, file removed");
        WipeRoot();
    }
}

#ifdef PM_NVAPI_SDK
static void SdkLayout()
{
    std::printf("layout mirrors vs the official SDK header\n");
    Check(sizeof(nvm::HdrCapsV3) == sizeof(NV_HDR_CAPABILITIES_V3) && nvm::Ver(sizeof(nvm::HdrCapsV3), 3) == NV_HDR_CAPABILITIES_VER3, "HDR caps V3: size and version word");
    Check(sizeof(nvm::EdidDataV2) == sizeof(NV_EDID_DATA_V2) && nvm::Ver(sizeof(nvm::EdidDataV2), 2) == NV_EDID_DATA_VER2, "EDID data V2: size and version word");
    struct { int bit; const char* name; } bits[] = { { 5, "DV" }, { 6, "HDR10+" }, { 7, "HDR10+ Gaming" } };
    for (auto& b : bits) {
        NV_HDR_CAPABILITIES_V3 sdk = {};
        if (b.bit == 5) sdk.isDolbyVisionSupported = 1; else if (b.bit == 6) sdk.isHdr10PlusSupported = 1; else sdk.isHdr10PlusGamingSupported = 1;
        nvm::HdrCapsV3 m; std::memcpy(&m, &sdk, sizeof(m));
        Check(m.flags == (1u << b.bit), std::string("caps bit known answer: ") + b.name);
    }
    NV_HDR_CAPABILITIES_V3 sdk = {}; sdk.hdr10plus_vsvdb.peak_luminance_index = 5;
    nvm::HdrCapsV3 m; std::memcpy(&m, &sdk, sizeof(m));
    Check(((m.hdr10plusVsvdb >> 4) & 15) == 5, "HDR10+ VSVDB field offset known answer");
    Check(int(OutputMode::Hdr10PlusGaming) == NV_DISPLAY_OUTPUT_MODE_HDR10PLUS_GAMING && int(OutputMode::Hdr10) == NV_DISPLAY_OUTPUT_MODE_HDR10 && nvm::kResourceInUse == NVAPI_RESOURCE_IN_USE, "mode values and RESOURCE_IN_USE match the SDK");
}
#endif

static const char* ConnText(Connector c) { return c == Connector::Hdmi ? "HDMI" : c == Connector::DisplayPort ? "DisplayPort" : c == Connector::Internal ? "internal" : "other"; }

static void DryRun()
{
    std::printf("dry run (read-only; the switch call is not resolved in this build)\n");
    NvapiBackend nv;
    std::printf("  driver interface: %s\n", nv.Available() ? "loaded" : "not available");
    const auto targets = ReadGamingTargets();
    const auto active = ReadActiveDisplays();
    std::printf("  active displays: %zu\n", targets.size());
    int capsRead = 0, modeRead = 0;
    for (const auto& t : targets) {
        std::printf("  display %s (%s), connector %s\n", t.key.c_str(), t.gdiName.c_str(), ConnText(t.connector));
        uint32_t id = 0;
        Status s = nv.DisplayIdFor(t.gdiName, id);
        std::printf("    display id: %s (raw %d) 0x%08x\n", StatusText(s), nv.lastStatus, id);
        if (s != Status::Ok) continue;
        GpuHdrCaps c;
        s = nv.GetCaps(id, c);
        std::printf("    caps V3: %s (raw %d) flags 0x%02x: HDR10+ %d, HDR10+ Gaming %d, DV %d\n", StatusText(s), nv.lastStatus, nv.rawCapsFlags, c.hdr10plus, c.hdr10plusGaming, c.dolbyVision);
        capsRead += s == Status::Ok;
        OutputMode m = OutputMode::Sdr;
        s = nv.GetOutputMode(id, m);
        std::printf("    output mode: %s (raw %d) %d = %s\n", StatusText(s), nv.lastStatus, int(m), s == Status::Ok ? ModeText(m) : "-");
        modeRead += s == Status::Ok;
        uint64_t reg = 0; bool haveReg = false; bool winHdr = false;
        for (const auto& a : active) if (a.record.key == t.key && a.record.edidRead) { reg = a.record.edid.hash; haveReg = true; winHdr = a.record.windowsHdr; }
        std::printf("    Windows HDR: %s; registry EDID: %s\n", winHdr ? "on" : "off", haveReg ? "read" : "none");
        for (int flag : { 0, 1 }) {
            std::vector<uint8_t> e;
            s = nv.ReadEdid(id, flag, e);
            const uint64_t h = e.empty() ? 0 : Fnv1a64(e.data(), e.size());
            std::printf("    GPU EDID (%s): %s (raw %d) %zu bytes, hash %016llx, equals registry EDID: %s\n", flag ? "raw" : "in use", StatusText(s), nv.lastStatus, e.size(),
                (unsigned long long)h, haveReg && s == Status::Ok ? (h == reg ? "yes" : "no") : "-");
        }
        std::printf("    ids cross-check (raw EDID): %s\n", haveReg && IdsAgree(nv, id, reg) ? "agree" : "disagree");
    }
    std::printf("  summary: caps read %d/%zu, output mode read %d/%zu, switch calls 0 (not resolved)\n", capsRead, targets.size(), modeRead, targets.size());
    Check(nv.Available(), "dry run: driver interface loaded");
    Check(!targets.empty() && capsRead == int(targets.size()) && modeRead == int(targets.size()), "dry run: caps and output mode read for every active display");
    OutputMode probe = OutputMode::Hdr10;
    Check(nv.SetOutputMode(0, probe) == Status::Error, "dry run: the real switch call is unavailable in this build");
}

int main(int argc, char** argv)
{
    bool dry = false;
    for (int i = 1; i < argc; ++i) if (!std::strcmp(argv[i], "--dry-run")) dry = true;
    Fake();
    {
        wchar_t exe[MAX_PATH] = {}; const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring d(exe, n < MAX_PATH ? n : 0); d = d.substr(0, d.find_last_of(L"\\/"));
#ifdef PM_NVAPI_SDK
        g_root = d + L"\\store_sdk";
#else
        g_root = d + L"\\store_nosdk";
#endif
        if (n && n < MAX_PATH) R3c();
        else Check(false, "exe path for the test store root");
    }
#ifdef PM_NVAPI_SDK
    SdkLayout();
#endif
    if (dry) DryRun();
    std::printf("hdr_gaming_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
