// hdr_watch_test: the HDR tier display watcher (pushmpc/include/pushmpc/hdr_watch.h). Synthetic part (CPU only, injected
// time): the 1.5 s debounce and the per-display change lines on anonymised EDIDs (hdr_tier_fakes.inc).
// --live <seconds>: read-only on the real system: the active displays' EDIDs (present device nodes only) beside the
// count of display nodes in the registry that hold an EDID, then the watcher started for <seconds> and stopped. Its
// hidden window is never shown. --dump <folder>: also writes each active EDID there (local cross-check only).
// Exit code 0 = all passed.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define _CRT_SECURE_NO_WARNINGS
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../../pushmpc/include/pushmpc/hdr_watch.h"
#include "hdr_tier_fakes.inc"

using namespace pm::hdr;
static int g_fail = 0, g_pass = 0;
static void Check(bool ok, const std::string& what)
{
    (ok ? g_pass : g_fail)++;
    std::printf("  %-78s [%s]\n", what.c_str(), ok ? "PASS" : "FAIL");
}
template <size_t N> static TierRecord Rec(const char* key, const char* inst, const unsigned char (&a)[N], bool hdr)
{
    TierRecord r; r.key = key; r.instance = inst; r.edidRead = true; r.edid = ParseEdid(a, N); r.windowsHdr = hdr;
    return r;
}
static bool Has(const std::vector<std::string>& v, const char* s) { for (const auto& l : v) if (l.find(s) != std::string::npos) return true; return false; }

static void Synthetic()
{
    std::printf("debounce\n");
    {
        Debounce d;
        Check(!d.Pending() && !d.Due(10000) && d.WaitMs(0) == -1, "idle: nothing pending, never due");
        d.Event(WatchEvent::MonitorRemoval, 1000); d.Event(WatchEvent::MonitorArrival, 1600); d.Event(WatchEvent::DisplayChange, 2400);
        Check(d.Pending() && d.WaitMs(2400) == 1500, "burst: waits 1.5 s from the last event");
        Check(!d.Due(2500) && !d.Due(3899), "burst: not due before 1.5 s after the last event");
        unsigned m = 0; int n = 0;
        Check(d.Due(3900, &m, &n), "burst: due at exactly 1.5 s after the last event");
        Check(n == 3 && m == (unsigned(WatchEvent::MonitorRemoval) | unsigned(WatchEvent::MonitorArrival) | unsigned(WatchEvent::DisplayChange)), "burst: one decision carries all 3 events and their kinds");
        Check(!d.Due(3901) && !d.Due(99999) && !d.Pending(), "burst: decided once, then quiet");
        Check(EventMaskText(m) == "arrival+removal+display-change", "event text lists the kinds");
    }
    {
        Debounce d; int decisions = 0;
        for (int64_t t = 0; t <= 6000; t += 1000) d.Event(WatchEvent::PollChange, t);   // events every 1 s keep it waiting
        for (int64_t t = 0; t <= 6000; t += 100) decisions += d.Due(t);
        Check(decisions == 0, "events closer than 1.5 s keep the decision waiting");
        for (int64_t t = 6100; t <= 9000; t += 100) decisions += d.Due(t);
        Check(decisions == 1, "then one decision once quiet");
    }
    {
        Debounce d; int decisions = 0;
        d.Event(WatchEvent::DisplayChange, 0); for (int64_t t = 0; t < 3000; t += 50) decisions += d.Due(t);
        d.Event(WatchEvent::DisplayChange, 5000); for (int64_t t = 5000; t < 8000; t += 50) decisions += d.Due(t);
        Check(decisions == 2, "two separate bursts: two decisions");
    }

    std::printf("change lines\n");
    Policy p; DisplayState none;
    auto state = [](const TierRecord& r) { DisplayState s; s.edid = r.edid; s.windowsHdr = r.windowsHdr; s.connector = Connector::Hdmi; return s; };
    const TierRecord monHdr = Rec("a:1", "MON\\1", kMonitorHdr10Mode, true), monDv = Rec("a:1", "MON\\1", kMonitorDvMode, true);
    const TierRecord tvOn = Rec("a:2", "TVGAME\\1", kTvGameModeOn, true), tvOff = Rec("a:2", "TVPLAIN\\1", kTvGameModeOff, true);
    Check(monHdr.edid.valid && monDv.edid.valid && tvOn.edid.valid && tvOff.edid.valid, "fakes parse valid");
    {
        auto l = ChangeLines({ monHdr }, { monHdr }, TitleTier::Hdr10, p, state);
        Check(l.empty(), "same hash, same device: no change line");
    }
    {
        auto l = ChangeLines({ monHdr }, { monDv }, TitleTier::Hdr10, p, state);
        Check(l.size() == 1 && Has(l, "EDID changed") && Has(l, "->"), "monitor menu switch (same device, new EDID): one 'EDID changed' line");
        Check(Has(l, "dv 1") && Has(l, "dv 0"), "the line shows old (no DV) and new (DV) tiers");
        Check(monHdr.edid.hash != monDv.edid.hash, "the two monitor modes hash differently");
    }
    {
        auto l = ChangeLines({ monHdr, tvOff }, { monHdr, tvOn }, TitleTier::Hdr10Plus, p, state);
        Check(l.size() == 1 && Has(l, "device changed") && Has(l, "display a:2"), "TV mode switch (new device node on the same target): one 'device changed' line");
        Check(Has(l, "hdr10+ 1") && Has(l, "allm 1"), "new TV record shows HDR10+ and ALLM");
        Check(Has(l, "no Gaming caps"), "logged route: no caps known -> HDR10 static, no Gaming caps");
    }
    {
        auto l = ChangeLines({ monHdr, tvOn }, { monHdr }, TitleTier::Hdr10, p, state);
        Check(l.size() == 1 && Has(l, "gone"), "display gone: one 'gone' line");
        auto l2 = ChangeLines({ monHdr }, { monHdr, tvOn }, TitleTier::Hdr10, p, state);
        Check(l2.size() == 1 && Has(l2, "new display"), "display arrives: one 'new display' line");
    }
    {
        TierRecord off = monHdr; off.windowsHdr = false;
        auto l = ChangeLines({ monHdr }, { off }, TitleTier::Hdr10, p, state);
        Check(l.size() == 1 && Has(l, "HDR off") && Has(l, "SDR tone map"), "poll-detected HDR flip: 'HDR off' line, route SDR tone map");
    }
    {
        TierRecord noEdid = monHdr; noEdid.edidRead = false; noEdid.edid = EdidCaps{};
        auto l = ChangeLines({ monHdr }, { noEdid }, TitleTier::Hdr10, p, state);
        Check(l.size() == 1 && Has(l, "no EDID"), "EDID unreadable: logged as 'no EDID', never guessed");
    }
    {
        auto l = ChangeLines({}, {}, TitleTier::Hdr10, p, state);
        Check(l.empty(), "no displays before and after: nothing");
    }
    (void)none;
}

#ifdef _WIN32
// display device nodes in the registry (present or not) whose hardware key holds an EDID: read-only, for the count only
static int RegistryEdidNodes(int* presentOut)
{
    ULONG len = 0; int withEdid = 0, present = 0;
    if (CM_Get_Device_ID_List_SizeW(&len, L"DISPLAY", CM_GETIDLIST_FILTER_ENUMERATOR) != CR_SUCCESS || !len) return -1;
    std::vector<wchar_t> buf(len);
    if (CM_Get_Device_ID_ListW(L"DISPLAY", buf.data(), len, CM_GETIDLIST_FILTER_ENUMERATOR) != CR_SUCCESS) return -1;
    for (const wchar_t* id = buf.data(); *id; id += wcslen(id) + 1) {
        DEVINST dev = 0; bool isPresent = true;
        if (CM_Locate_DevNodeW(&dev, const_cast<wchar_t*>(id), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) {
            isPresent = false;
            if (CM_Locate_DevNodeW(&dev, const_cast<wchar_t*>(id), CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS) continue;
        }
        HKEY key = nullptr;
        if (CM_Open_DevNode_Key(dev, KEY_READ, 0, RegDisposition_OpenExisting, &key, CM_REGISTRY_HARDWARE) != CR_SUCCESS || !key) continue;
        DWORD bytes = 0, vt = 0;
        if (RegQueryValueExW(key, L"EDID", nullptr, &vt, nullptr, &bytes) == ERROR_SUCCESS && bytes >= 128) { ++withEdid; present += isPresent; }
        RegCloseKey(key);
    }
    if (presentOut) *presentOut = present;
    return withEdid;
}

static void Live(int seconds, const char* dump)
{
    std::printf("live (read-only)\n");
    const auto act = ReadActiveDisplays();
    int read = 0, valid = 0, badSums = 0;
    for (size_t i = 0; i < act.size(); ++i) {
        const auto& a = act[i];
        read += a.record.edidRead; valid += a.record.edidRead && a.record.edid.valid; badSums += a.record.edid.badChecksums;
        std::printf("  active %s: %s, %zu bytes, %s, %s\n", a.record.key.c_str(), a.how.c_str(), a.edid.size(), TiersText(a.record).c_str(), a.record.windowsHdr ? "HDR on" : "HDR off");
        if (dump && !a.edid.empty()) {
            const std::string fn = std::string(dump) + "/active-edid-" + std::to_string(i) + ".bin";
            if (FILE* f = std::fopen(fn.c_str(), "wb")) { std::fwrite(a.edid.data(), 1, a.edid.size(), f); std::fclose(f); }
        }
    }
    int present = 0; const int nodes = RegistryEdidNodes(&present);
    std::printf("  active displays %zu, EDIDs read %d, valid %d, bad checksums %d; registry display nodes with an EDID %d (present %d)\n", act.size(), read, valid, badSums, nodes, present);
    Check(!act.empty() && read == int(act.size()), "every active display gave an EDID from its present node");
    Check(valid == read && badSums == 0, "every active EDID parses valid, all checksums OK");
    Check(nodes >= present && present >= read, "registry nodes >= present nodes >= active reads");

    DisplayWatcher w; int lines = 0;
    std::mutex mu;
    const bool ok = w.Start([&](const std::string& l) { std::lock_guard<std::mutex> lk(mu); ++lines; std::printf("  [watch] %s\n", l.c_str()); std::fflush(stdout); },
                            [](const TierRecord& r) { DisplayState s; s.edid = r.edid; s.windowsHdr = r.windowsHdr; return s; });
    Check(ok, "watcher started (hidden window created, never shown)");
    Check(w.CmRegistered(), "monitor arrival/removal notification registered");
    Sleep(DWORD(seconds) * 1000);
    // the event path end to end: three poll notes (posted to the watcher's own hidden window) -> one decision 1.5 s later
    const int before = w.Decisions(), linesBefore = lines;
    for (int i = 0; i < 3; ++i) { w.NotePoll(); Sleep(200); }
    Sleep(2500);
    Check(w.Decisions() == before + 1, "3 poll notes 200 ms apart: one debounced decision");
    Check(lines > linesBefore, "the decision was logged");
    const int decisions = w.Decisions();
    w.Stop();
    std::printf("  watcher: %d decisions (start snapshot included), %d log lines in %d s\n", decisions, lines, seconds);
    Check(decisions >= 1, "watcher took its start snapshot");
}
#endif

int main(int argc, char** argv)
{
    int live = 0; const char* dump = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--live") && i + 1 < argc) live = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--dump") && i + 1 < argc) dump = argv[++i];
    }
    Synthetic();
#ifdef _WIN32
    if (live > 0) Live(live, dump);
#endif
    std::printf("hdr_watch_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
