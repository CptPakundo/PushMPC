// Headless check of the Auto rules (no GPU): prints the decision for a few sources, displays and GPU families.
#include "../src/PushMpcAuto.h"
#include "../src/PushMpcLearned.h"
#include "../src/PushMpcExtras.h"
#include "../../logic/vrr/policy.h"
#include "../src/PushMpcShows.h"
#include "../src/PushMpcAdmission.h"
#include "../src/PushMpcNrWire.h"   // W3: the filter's NR wiring rows
#include <atomic>
#include "../src/PushMpcPacing.h"
#include "../src/PushMpcOsdText.h"   // P814: the on-screen status text rows
#include "../src/PushMpcOsdGraph.h"  // P875: the status-box graph data model
#include "../../pushmpc/include/pushmpc/unlocks.h"
#include "../../pushmpc/include/pushmpc/dlssg_route.h"
#include "../../pushmpc/include/pushmpc/cold_groups.h"
#include "../../pushmpc/include/pushmpc/grain_meter_capture.h"
#include "../../pushmpc/include/pushmpc/grain_meter.h"
#include "../../pushmpc/include/pushmpc/pushcore_abi.h"   // P392: the grain removal ABI rows
#include "../../pushmpc/include/pushmpc/eabi_settings.h"  // P405: the E-ABI rows
#include "../../pushmpc/include/pushmpc/dmlvfg_caps.h"   // P832: the DirectML VFG decision rows
#include <cstddef>
#include "../../pushmpc/include/pushmpc/PushCoreGrain.h"   // P499: MakeConsts (merge levels 0 = passthrough)
#include <cstdio>
#include <cstring>
#include <chrono>
#include <bit>
#include <random>
#include <limits>
#include <map>
#include <list>
using namespace pm;
// W3c: with the default 1 MB stack the run stopped with a stack overflow (0xC00000FD) once Source grew by one field; with 8 MB
// it passes (cause not pinned down). Set here, so every build line (CMake, the CI workflows' cl lines, local scripts) gets it
#pragma comment(linker, "/STACK:8388608")
// W3c: Neural Rendering Auto's hand-drawn switch-off lands at the next scene cut (NrCutHold -> Source::nrCut -> Decide), Balanced.
// Its own non-inlined function: its locals stay out of main's frame. Returns the number of failed rows.
static __declspec(noinline) int W3cCutHoldRows(const Source& low1080, const Display& d60)
{
    int fails = 0;
    auto check = [&](bool ok, const wchar_t* what, const std::wstring& detail = L"") { wprintf(L"  %-74ls [%ls]%ls%ls\n", what, ok ? L"PASS" : L"FAIL", detail.empty() ? L"" : L"  ", detail.c_str()); fails += ok ? 0 : 1; };
    // W3c-2: the filter's apply-now rule (NrCutDue): due only while released (2) with NR still running
    check(NrCutDue(2, true) && !NrCutDue(2, false) && !NrCutDue(1, true) && !NrCutDue(0, true) && !NrCutDue(0, false),
          L"NR cut hold: switch-off due only released + NR still running (W3c-2)");
    // W3c-3 (c): NR stopped during the hold (state 1, no input change): back to 0, no release even though a cut came; NR running
    // again starts a fresh hold whose baseline is the count then (the cut during the gap does not release it)
    {
        NrCutHold h; const int a = h.Step(true, true, true, 4, false);
        const int b = h.Step(true, true, false, 5, false); const bool relB = h.released;
        const int c1 = h.Step(true, true, true, 5, false); const int c2 = h.Step(true, true, true, 5, false); const bool relC = h.released;
        const int d1 = h.Step(true, true, true, 6, false); const bool relD = h.released;
        const int e = h.Step(true, true, false, 6, false);   // state 2 is not reset by NR off (off by design there)
        check(a == 1 && b == 0 && !relB && c1 == 1 && c2 == 1 && !relC && h.baseCuts == 5 && d1 == 2 && relD && e == 2,
              L"NR cut hold: NR stopped while held -> 0, no release; fresh baseline on re-entry; released stays (W3c-3)",
              std::format(L"{} {}{} {} {}{} {}{} {}", a, b, relB ? L"r" : L"", c1, c2, relC ? L"r" : L"", d1, relD ? L"r" : L"", e));
    }
    // W3c-3 (b): a route switch while the switch-off is due takes no raise (a step-down still applies); not due: the plan's
    check(NrDueRouteMultiplier(true, 3, 4) == 3 && NrDueRouteMultiplier(true, 4, 3) == 3 && NrDueRouteMultiplier(true, 3, 3) == 3 &&
          NrDueRouteMultiplier(false, 3, 4) == 4 && NrDueRouteMultiplier(false, 4, 3) == 3,
          L"NR cut hold: no multiplier raise rides a due switch-off; step-down applies (W3c-3)");
    check(!NrRevertNr(2, true) && !NrRevertNr(2, false) && NrRevertNr(1, true) && NrRevertNr(0, true) && !NrRevertNr(0, false),
          L"NR cut hold: a did-not-hold revert never brings NR back once released (W3c-3)");
    wprintf(L"  (W3c-2 stack note: sizeof Source %zu, Choice %zu, Settings %zu bytes)\n", sizeof(Source), sizeof(Choice), sizeof(Settings));
    Settings sa; sa.cleanUp = kNrAuto; sa.nrPreset = NrPreset::Balanced;
    struct T { int cls; uint64_t cuts; bool input; bool newFile; };
    // drives the hold like the filter's tick: the running graph's NR is the last applied plan's; returns c.nr per step
    auto run = [&](std::initializer_list<T> steps, int& flips, int& releases) {
        NrCutHold h; bool running = true; flips = 0; releases = 0; std::vector<int> out;
        for (const T& t : steps) {
            if (t.newFile) { h.NewFile(); running = true; }
            Source sc = low1080; sc.contentClass = t.cls; sc.contentConf = t.cls ? 0.9f : 0.0f;
            const bool pickOff = !NrAutoPick(sa.nrPreset, sc.contentClass, sc.contentCg).on;
            sc.nrCut = h.Step(true, pickOff, running, t.cuts, t.input);
            releases += h.released ? 1 : 0;
            const Choice c = Decide(sa, sc, d60, {}, {});
            if (c.nr != running && !t.newFile) ++flips;
            running = c.nr; out.push_back(c.nr ? 1 : 0);
        }
        return out;
    };
    int f1, r1, f2, r2, f3, r3, f4, r4;
    // (1) class leaves hand-drawn before any cut: 0 flips
    const auto o1 = run({ { 3, 5, false, false }, { 1, 5, false, false }, { 1, 5, false, false }, { 3, 5, false, false }, { 3, 6, false, false } }, f1, r1);
    // (2) exactly one switch, at the cut (step 3 sees the count move)
    const auto o2 = run({ { 3, 5, false, false }, { 1, 5, false, false }, { 1, 5, false, false }, { 1, 6, false, false }, { 1, 6, false, false }, { 1, 7, false, false } }, f2, r2);
    // (3) 1 -> 3 -> 1 after the switch-off: latched off; an input change ends the latch (live action runs again)
    const auto o3 = run({ { 1, 0, false, false }, { 1, 1, false, false }, { 3, 2, false, false }, { 1, 3, false, false }, { 3, 3, false, false }, { 3, 3, true, false }, { 3, 3, false, false } }, f3, r3);
    // (4) baseline at detection (cuts before it do not release); a new file resets (NR runs while measuring)
    const auto o4 = run({ { 3, 9, false, false }, { 1, 9, false, false }, { 1, 9, false, false }, { 1, 10, false, false }, { 0, 0, false, true }, { 1, 0, false, false }, { 1, 0, false, false } }, f4, r4);
    using V = std::vector<int>;
    const bool okRows = o1 == V{ 1, 1, 1, 1, 1 } && f1 == 0 && r1 == 0 &&
                        o2 == V{ 1, 1, 1, 0, 0, 0 } && f2 == 1 && r2 == 1 &&
                        o3 == V{ 1, 0, 0, 0, 0, 1, 1 } && f3 == 2 && r3 == 1 &&
                        o4 == V{ 1, 1, 1, 0, 1, 1, 1 } && f4 == 1 && r4 == 1;
    auto vs = [](const std::vector<int>& v) { std::wstring s; for (int x : v) s += x ? L'1' : L'0'; return s; };
    check(okRows, L"NR Auto cut hold: no flip when the class leaves before the cut; one switch at the cut; latched off through 1->3->1 until an input change; baseline at detection, reset on a new file",
          std::format(L"{} f{} r{} | {} f{} r{} | {} f{} r{} | {} f{} r{}", vs(o1), f1, r1, vs(o2), f2, r2, vs(o3), f3, r3, vs(o4), f4, r4));
    // (5) the held plan carries NR's cost: Balanced held (class 1) = Maximum on class 1 (same nr) in multiplier and cost;
    // released (nrCut 2) has nr off and its note; the held note names the cut
    Source s1 = low1080; s1.contentClass = 1; s1.contentConf = 0.9f;
    Source s1h = s1; s1h.nrCut = 1; Source s1r = s1; s1r.nrCut = 2;
    Settings sm = sa; sm.nrPreset = NrPreset::Maximum;
    const Choice ch = Decide(sa, s1h, d60, {}, {}), cm = Decide(sm, s1, d60, {}, {}), cr = Decide(sa, s1r, d60, {}, {}), cn = Decide(sa, s1, d60, {}, {});
    check(ch.nr && ch.nrAuto && ch.nrDials == NrPresetDials(NrPreset::Balanced) && ch.multiplier == cm.multiplier && std::fabs(ch.predictedMs - cm.predictedMs) < 1e-9 &&
          ch.cleanNote == L"on, Balanced (hand-drawn animation measured: off at the next scene cut)" &&
          !cr.nr && !cr.nrAuto && cr.cleanNote.rfind(L"off, Balanced: hand-drawn animation, switched off at a scene cut", 0) == 0 &&
          cr.multiplier == cn.multiplier && cr.predictedMs == cn.predictedMs && cr.predictedMs <= ch.predictedMs,
          L"NR Auto cut hold through Decide: held = NR's cost and dials (as Maximum's), note names the cut; released = the plain off plan",
          std::format(L"held {} {}x {:.2f} ms '{}' | max {}x {:.2f} | released {} {}x {:.2f} '{}' | off {}x {:.2f}", int(ch.nr), ch.multiplier, ch.predictedMs, ch.cleanNote,
                      cm.multiplier, cm.predictedMs, int(cr.nr), cr.multiplier, cr.predictedMs, cr.cleanNote, cn.multiplier, cn.predictedMs));
    return fails;
}
static void Run(const char* what, Source s, Display d, Settings st = {}, Gpu g = {}, Costs c = {})
{
    const Choice r = Decide(st, s, d, c, g);
    wprintf(L"%-40hs %ls M=%d q=%d SR=%d L%d%ls %ls style %d out %ux%u NR=%d HDR=%d%ls DB=%d  %.1f/%.1f ms\n    smoother: %ls\n    stopped: %ls\n    sharper: %ls | clean: %ls | hdr: %ls\n    cut guard: %ls\n",
        what, FgMethodLabel(r.fgMethod), r.multiplier, r.fgQuality, r.sr, r.srLevel, r.artifactReduction ? L" (AR)" : L"", UpscalerStr(r.srMethod), r.srFamily,
        r.outW, r.outH, r.nr, r.hdr, r.hdrItm ? L" (ITM)" : L"", r.deband, r.predictedMs, r.budgetMs,
        r.smootherNote.c_str(), r.stoppedAt.c_str(), r.sharperNote.c_str(), r.cleanNote.c_str(), r.hdrNote.c_str(), r.guardNote.c_str());
}
static Gpu Family(uint32_t f, const wchar_t* name)
{
    Gpu g; g.family = f; g.name = name; g.available = 0;
    auto on = [&](uint32_t c) { g.available |= 1u << c; };
    const bool rtx = f >= kRtx50 && f <= kRtx20, nv = f >= kRtx50 && f <= kGtx;
    if (f == kRtx50 || f == kRtx40 || f == kRtx30) on(kCapVfg);
    if (rtx && f != kRtx20) on(kCapDlssg);
    on(kCapPushFlow); on(kCapFsrFg); on(kCapFsrSr); on(kCapNis);
    if (f == kRdna4) on(kCapFsr4Fg);
    if (!nv && f != kIntel) on(kCapFrc);
    if (rtx) { on(kCapRtxVsr); on(kCapVsrFamilies); on(kCapRtxHdr); on(kCapNr); }
    if (f == kRdna4 || f == kRdna3) on(kCapNr);
    for (auto& r : g.reason) r = L"not on this GPU";
    return g;
}
// the checks written for the multiplier-first ladder (Auto before the presets) run it as Prefer smoothness
static Settings Ladder() { Settings s; s.preset = AutoPreset::Smoothness; return s; }
// the budget-edge checks (cadence, spare, route cost) at the quality they were written for: Medium, so that Prefer
// smoothness's Low for a higher multiplier does not step around the edge they test
static Settings LadderMed() { Settings s = Ladder(); s.fgQuality = FgQuality::Medium; return s; }
static uint32_t CoreFgFor(FgMethod m) { return uint32_t(int(m) - 1); }   // the filter's / vsplugin's mapping onto PUSHCORE_FG_*
int main()
{
    Display d4k{ L"4K 240", 239.96, 3840, 2160, false };
    Display d4kVrr = d4k; d4kVrr.vrr = true; d4kVrr.fullscreen = true;   // G-SYNC fullscreen-only: VRR means the player is fullscreen
    Display d60{ L"60", 60.0, 1920, 1080, false };
    Display d144{ L"1440p144", 144.0, 2560, 1440, false };
    Display d120{ L"4K 120", 119.88, 3840, 2160, false };
    Run("1080p23.976 Blu-ray, 240 Hz fixed", { 1920, 1040, 23.976, false, 0.5 }, d4k);
    Run("1080p23.976 Blu-ray, 240 Hz VRR", { 1920, 1040, 23.976, false, 0.5 }, d4kVrr);
    Display d4kBattery = d4k; d4kBattery.battery = true;
    Run("on battery (Light), 240 Hz", { 1920, 1040, 23.976, false, 0.12 }, d4kBattery);
    Run("1080p23.976 web rip, 240 Hz", { 1920, 1080, 23.976, false, 0.12 }, d4k);
    Run("1080p60 -> 4K 240", { 1920, 1080, 59.94, false, 0.3 }, d4k);
    Run("4K23.976 remux", { 3840, 1608, 23.976, false, 0.45 }, d4k);
    Run("1080p23.976 on 60 Hz", { 1920, 1080, 23.976, false, 0.5 }, d60);
    Run("1080p23.976 on 1440p144", { 1920, 1080, 23.976, false, 0.5 }, d144);
    Run("1080p23.976 on 4K 120", { 1920, 1080, 23.976, false, 0.5 }, d120);
    Display hdr = d4k; hdr.hdr = true;
    Run("1080p23.976 SDR, Windows HDR on", { 1920, 1080, 23.976, false, 0.5 }, hdr);
    Run("SDR web rip 0.22, Windows HDR on", { 1920, 1080, 23.976, false, 0.22 }, hdr);
    Settings rtxHdr; rtxHdr.hdrMethod = HdrMethod::Rtx;
    Run("HDR method RTX Video HDR (user)", { 1920, 1080, 23.976, false, 0.12 }, hdr, rtxHdr);
    Settings boostOff; boostOff.hdrBoost = HdrBoost::Off;
    Run("HDR boost Off (user)", { 1920, 1080, 23.976, false, 0.5 }, hdr, boostOff);
    Settings noLimit; noLimit.hdrLimit = false;
    Run("bright-scene limit off (user)", { 1920, 1080, 23.976, false, 0.5 }, hdr, noLimit);
    Settings high; high.fgQuality = FgQuality::High;
    Run("FG quality High (user), 240 fixed", { 1920, 1040, 23.976, false, 0.5 }, d4k, high);
    Settings dl; dl.fgMethod = FgMethod::Dlssg;
    Run("method DLSS-G (user), VRR", { 1920, 1040, 23.976, false, 0.5 }, d4kVrr, dl);
    Costs costly; costly.card = 6.0;
    Run("RTX 30 (3060-class priors), 240 fixed", { 1920, 1080, 23.976, false, 0.5 }, d4k, {}, Family(kRtx30, L"RTX 3060"), costly);
    Costs slow; slow.card = 12.0;
    Run("RTX 30 too slow for VFG 2x", { 1920, 1080, 23.976, false, 0.5 }, d4k, {}, Family(kRtx30, L"RTX 3050"), slow);
    Run("RTX 20, 144 Hz", { 1920, 1080, 23.976, false, 0.5 }, d144, {}, Family(kRtx20, L"RTX 2080"), Costs{ .card = 4.0 });
    Run("GTX 1080, 60 Hz", { 1920, 1080, 23.976, false, 0.5 }, d60, {}, Family(kGtx, L"GTX 1080"), Costs{ .card = 6.0 });
    Run("RX 9070 XT, 4K 240, Windows HDR", { 1920, 1080, 23.976, false, 0.12 }, hdr, {}, Family(kRdna4, L"RX 9070 XT"), Costs{ .card = 2.2 });
    Run("RX 7900, 1440p144", { 1920, 1080, 23.976, false, 0.5 }, d144, {}, Family(kRdna3, L"RX 7900"), Costs{ .card = 2.4 });
    Run("Intel Arc, 60 Hz", { 1920, 1080, 23.976, false, 0.5 }, d60, {}, Family(kIntel, L"Arc A770"), Costs{ .card = 5.0 });
    // ---- F1: G-SYNC scope = min(application mode 0x1194F158, global mode 0x1094F1F7), missing = driver default 1
    wprintf(L"\n[VRR scope] mode/request -> windowed | fullscreen\n");
    const int cases[][2] = { { -1, -1 }, { 1, 1 }, { 2, 2 }, { 2, 1 }, { 1, 2 }, { 0, 2 }, { 2, 0 }, { 2, -1 }, { -1, 2 } };
    for (const auto& c : cases) {
        VrrProbe w; w.mode = c[0]; w.request = c[1]; VrrDecide(w, true, true, false);
        VrrProbe f = w; VrrDecide(f, true, true, true);
        wprintf(L"  %2d/%2d scope %d: windowed %-3ls | fullscreen %-3ls  (%ls)\n", c[0], c[1], w.scope, w.active ? L"VRR" : L"off", f.active ? L"VRR" : L"off", f.how.c_str());
    }
    { VrrProbe n; n.mode = 2; n.request = 2; VrrDecide(n, false, false, true); wprintf(L"  2/2 on a fixed-refresh monitor: %ls (%ls)\n", n.active ? L"VRR" : L"off", n.how.c_str()); }
    // ---- AMD FreeSync (ADL, PushFPS 4.5.3 PushFreeSync.h): the NVIDIA rule with the driver default scope (fullscreen)
    wprintf(L"\n[VRR AMD FreeSync] capStatus/caps/stateStatus/useCases -> windowed | fullscreen\n");
    const int amd[][4] = { { 0, 12, 0, 2 }, { 0, 12, 0, 0 }, { 0, 4, 0, 2 }, { 0, 0, 0, 0 }, { -1, 0, 0, 0 }, { 0, 12, -1, 2 } };
    for (const auto& c : amd) {
        const FreeSyncState f = FreeSyncFrom(c[0], c[1], c[2], c[3]);
        VrrProbe w; VrrDecideAmd(w, f, false); VrrProbe fs; VrrDecideAmd(fs, f, true);
        wprintf(L"  %2d/%2d/%2d/%d: windowed %-3ls | fullscreen %-3ls  (%ls)\n", c[0], c[1], c[2], c[3], w.active ? L"VRR" : L"off", fs.active ? L"VRR" : L"off", fs.how.c_str());
    }
    {
        // the user's state: global 1/1 inherited by mpc-hc64.exe
        VrrProbe w; w.mode = 1; w.request = 1; VrrDecide(w, true, true, false);
        VrrProbe f = w; VrrDecide(f, true, true, true);
        Display dw = d4k; dw.vrr = w.active; Display df = d4k; df.vrr = f.active;
        const Choice cw = Decide({}, { 1920, 1040, 23.976, false, 0.5 }, dw, {}, {}), cf = Decide({}, { 1920, 1040, 23.976, false, 0.5 }, df, {}, {});
        wprintf(L"  user's profile 1/1, clip A: windowed %dx %.1f fps (VRR %d), fullscreen %dx %.1f fps (VRR %d)  [expected 10x / 10x]\n",
                cw.multiplier, 23.976 * cw.multiplier, int(dw.vrr), cf.multiplier, 23.976 * cf.multiplier, int(df.vrr));
    }

    // ---- F8: first decision from the first timestamps (media type 29.97, timestamps 24.0)
    wprintf(L"\n[source interval] F8: media type 29.97 fps, timestamps 24.000 fps\n");
    {
        StepTracker t; long long pts = 0; int n = 0;
        const Choice byType = Decide({}, { 1920, 1080, 29.97, false, 0.26 }, d4k, {}, {});
        while (t.base <= 0) { t.Add(pts, n == 0, 1.0); pts += 416667; n++; }
        const double fps = 1000.0 / t.Step(1.0);
        const Choice byPts = Decide({}, { 1920, 1080, fps, false, 0.26 }, d4k, {}, {});
        wprintf(L"  measured after %d samples: %.3f ms (%.3f fps); Auto by type %dx (%.1f fps), by timestamps %dx (%.1f fps)  [expected 5x 120]\n",
                n, t.Step(1.0), fps, byType.multiplier, 29.97 * byType.multiplier, byPts.multiplier, fps * byPts.multiplier);
        // jitter (screen capture at 59.94 with +-4 ms timestamp jitter)
        StepTracker j; std::mt19937 rng(7); std::uniform_real_distribution<double> u(-40000.0, 40000.0); n = 0;
        while (j.base <= 0) { j.Add((long long)(n * 166833.0 + u(rng)), n == 0, 1.0); n++; }
        wprintf(L"  59.94 with +-4 ms jitter: %.3f ms (%.3f fps) after %d samples\n", j.Step(1.0), 1000.0 / j.Step(1.0), n);
        for (double jit : { 5000.0, 10000.0 }) { StepTracker k; std::uniform_real_distribution<double> uj(-jit, jit); int m = 0; while (k.base <= 0) { k.Add((long long)(m * 166833.0 + uj(rng)), m == 0, 1.0); m++; } wprintf(L"  59.94 with +-%.1f ms jitter: %.3f ms (%.3f fps)\n", jit / 1e4, k.Step(1.0), 1000.0 / k.Step(1.0)); }
        // a real change of frame rate (24 -> 30) is re-measured once, after ~3 windows; a short burst is not
        StepTracker r; pts = 0; int ev2 = -1;
        for (n = 0; n < 40; n++) { r.Add(pts, n == 0, 1.0); pts += 417083; }
        for (int k = 0; k < 20; k++) { r.Add(pts, false, 1.0); pts += 333667; }
        const double afterBurst = r.Step(1.0);
        for (int k = 0; k < 140 && ev2 < 0; k++) { if (r.Add(pts, false, 1.0) == StepTracker::Remeasured) ev2 = k; pts += 333667; }
        wprintf(L"  24 fps, 20 steps at 30 fps: %.3f ms kept; sustained 30 fps: re-measured %.3f ms after %d more steps\n", afterBurst, r.Step(1.0), ev2);
    }

    // ---- F9: playback rate (the interval is divided by the rate at once; one decision per change)
    wprintf(L"\n[playback rate] F9: clip A 23.976, 240 Hz fixed and VRR\n");
    {
        StepTracker t; long long pts = 0;
        for (int n = 0; n < 9; n++) { t.Add(pts, n == 0, 1.0); pts += 417083; }
        const Choice fresh = Decide({}, { 1920, 1040, 23.976, false, 0.5 }, d4k, {}, {});
        for (double rate : { 2.0, 0.5, 1.0 }) {
            const double fps = 1000.0 / t.Step(rate);
            const Choice c = Decide({}, { 1920, 1040, fps, false, 0.5 }, d4k, {}, {}), v = Decide({}, { 1920, 1040, fps, false, 0.5 }, d4kVrr, {}, {});
            wprintf(L"  %.1fx: source %.3f fps -> fixed %dx %.1f fps | VRR %dx %.1f fps  (%ls)\n", rate, fps, c.multiplier, fps * c.multiplier, v.multiplier, fps * v.multiplier, c.stoppedAt.c_str());
            // the timestamps at that rate do not move the interval (no re-decision from them)
            for (int n = 0; n < 100; n++) { if (t.Add(pts, n == 0, rate) != StepTracker::None) wprintf(L"    unexpected re-measure at %.1fx\n", rate); pts += (long long)(417083 / rate); }
            if (rate == 1.0) wprintf(L"  back at 1.0x: %dx, fresh start: %dx  [%ls]\n", c.multiplier, fresh.multiplier, c.multiplier == fresh.multiplier ? L"same" : L"DIFFERENT");
        }
    }

    // ---- F4: diagnostics anonymisation (linear scan; the RC1 crash was std::regex_error on a long log)
    wprintf(L"\n[anonymise] F4\n");
    {
        wchar_t prof[MAX_PATH] = {}, user[256] = {}; DWORD un = 256;
        GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH); GetUserNameW(user, &un);
        std::wstring log = L"PushMPC diagnostics\r\n";
        for (int i = 0; i < 400; i++)
            log += std::format(L"08:09:{:02}.{:03} [1234] opened \"E:\\Users\\{}\\Videos\\Shows, Movies and More\\Some Show\\Some Show - Episode 2   [SomeGroup].mkv\" and {}\\Videos\\clip {}.MP4; "
                               L"name OtherShow.S01E01.avi; core {}\\pushcore.dll; VSR 1.264 ms, 0.329 H.264-equivalent; C:\\Program Files\\MPC-HC\\mpc-hc64.exe; E:\\Users\\{}\\Downloads\\x; \\\\nas\\share\\movie.m2ts\r\n",
                               i % 60, i, user, prof, i, prof, user);
        log += std::wstring(20000, L'x') + L".mkv\r\n" + std::wstring(5000, L'a') + L" b.mkv c";
        const auto t0 = GetTickCount64();
        const std::wstring a = Anonymise(log);
        const auto ms = GetTickCount64() - t0;
        auto has = [&](const std::wstring& n) { return !n.empty() && a.find(n) != std::wstring::npos; };
        const size_t line2 = a.find(L"\r\n") + 2;
        wprintf(L"  %zu chars in %llu ms; user name %ls, profile %ls, 'SomeGroup' %ls, 'OtherShow' %ls, 'clip 3' %ls, 'movie' %ls, Program Files kept %ls, '1.264 ms' kept %ls, 'H.264' kept %ls\n",
                log.size(), ms, has(user) ? L"LEFT" : L"gone", has(prof) ? L"LEFT" : L"gone", has(L"SomeGroup") ? L"LEFT" : L"gone", has(L"OtherShow") ? L"LEFT" : L"gone",
                has(L"clip 3") ? L"LEFT" : L"gone", has(L"movie") ? L"LEFT" : L"gone", has(L"C:\\Program Files\\MPC-HC") ? L"yes" : L"NO", has(L"1.264 ms") ? L"yes" : L"NO", has(L"H.264-equivalent") ? L"yes" : L"NO");
        wprintf(L"  line 1: %ls\n", a.substr(line2, a.find(L"\r\n", line2) - line2).c_str());
        // round 2: the project's repository URL survives (its owner name may contain the user name); the rest does not
        const std::wstring repo = pm::anon::RepoKey();
        const std::wstring r = Anonymise(std::format(L"feed https://{}/releases/latest/download/release.json; HTTPS://{}; user {} at {}\\x; host ok", repo, repo, user, prof));
        size_t keptN = 0; for (size_t p = 0; (p = r.find(repo, p)) != std::wstring::npos; p += repo.size()) ++keptN;
        std::wstring rest = r; for (size_t p; (p = rest.find(repo)) != std::wstring::npos;) rest.erase(p, repo.size());
        wprintf(L"  repository URL kept %zu of 2 (case-insensitive match restores the canonical spelling), user name outside it %ls, profile %ls  [%ls]\n",
                keptN, rest.find(user) != std::wstring::npos ? L"LEFT" : L"gone", r.find(prof) != std::wstring::npos ? L"LEFT" : L"gone",
                keptN == 2 && rest.find(user) == std::wstring::npos && r.find(prof) == std::wstring::npos ? L"PASS" : L"FAIL");
    }

    // round 2: the host player from the exe name (MPC-BE support; window class and reopen per host)
    {
        const bool ok = HostFromExe(L"C:\\Program Files\\MPC-HC\\mpc-hc64.exe") == Host::MpcHc && HostFromExe(L"E:\\x\\MPC-BE x64\\MPC-BE64.EXE") == Host::MpcBe &&
                        HostFromExe(L"PotPlayerMini64.exe") == Host::PotPlayer && HostFromExe(L"auto_test.exe") == Host::Other &&
                        wcscmp(HostWindowClass(Host::MpcBe), L"MPC-BE") == 0 && wcscmp(HostWindowClass(Host::MpcHc), L"MediaPlayerClassicW") == 0 &&
                        HostCanReopen(Host::MpcBe) && !HostCanReopen(Host::PotPlayer) && HostWindowClass(Host::Other) == nullptr;
        wprintf(L"\n[host player] mpc-hc64 / MPC-BE64 / PotPlayerMini64 / other, window classes, reopen  [%ls]; this process: %ls\n", ok ? L"PASS" : L"FAIL", HostName());
    }
    // P264: a content class drives a mid-play plan change only once settled (pm::ContentSettleGate): replayed window traces
    {
        struct Seg { double t0, t1; float pd, img; };   // per 0.5 s window: drawn probability, image model's (< 0 none)
        struct Out { int plan = 0, changes = 0; double firstT = -1, lastT = -1; };
        // runs ContentDetect's cues-only integrator (kDecay 0.97, kOn 6, kOff 4, kClip 3) over the segments when key < 0,
        // else a fixed class key; the Auto side re-decides every window like a 0.5 s tick
        auto run = [](const std::vector<Seg>& segs, int plan0, int fixedKey) {
            ContentSettleGate g; Out o; o.plan = plan0; double L = 0; int cls = 0;
            for (const Seg& s : segs)
                for (double t = s.t0; t < s.t1 - 1e-9; t += kContentWindowSec) {
                    const double q = std::clamp(double(s.pd), 1e-4, 1.0 - 1e-4);
                    L = 0.97 * L + std::clamp(std::log(q / (1.0 - q)), -3.0, 3.0);
                    if (L > 6.0) cls = 1; else if (L < -4.0) cls = 3;
                    const int key = fixedKey >= 0 ? fixedKey : cls * 2;
                    g.Push(key, s.pd, s.img);
                    if (key != o.plan && g.Evaluate(o.plan / 2 == 0).settled) { o.plan = key; ++o.changes; if (o.firstT < 0) o.firstT = t; o.lastT = t; }
                }
            return o;
        };
        // pk-a (P261, anime): measuring, a false "not drawn" stretch, drawn, a false "not drawn" for ~12 s, drawn again
        const std::vector<Seg> pkaCues = { {0, 4, 0.6f, -1}, {4, 8.5, 0.05f, -1}, {8.5, 21, 0.97f, -1}, {21, 33, 0.0f, -1}, {33, 40, 0.97f, -1} };
        std::vector<Seg> pkaModel = pkaCues; for (Seg& s : pkaModel) s.img = 0.95f;   // the image model reads drawn throughout
        const Out a = run(pkaCues, 0, -1), b = run(pkaModel, 0, -1);
        const bool okA = a.plan == 2 && a.changes == 1, okB = b.plan == 2 && b.changes == 1;
        wprintf(L"\n[content settle] pk-a flips, cues only: plan ends drawn after %d change(s) (first at %.1f s), the 12 s false \"not drawn\" withheld  [%ls]\n", a.changes, a.firstT, okA ? L"PASS" : L"FAIL");
        wprintf(L"[content settle] pk-a flips, image model reads drawn: plan ends drawn after %d change(s) (first at %.1f s)  [%ls]\n", b.changes, b.firstT, okB ? L"PASS" : L"FAIL");
        // 3D CG animation (clip A, P257): a drawn reading at 92 % for 14 s that the settle gate must not act on (3D CG is in the not-drawn class)
        const std::vector<Seg> cgCues = { {0, 14, 0.92f, -1}, {14, 30, 0.05f, -1} }, cgModel = { {0, 14, 0.92f, 0.05f}, {14, 30, 0.05f, 0.03f} };
        const Out c = run(cgCues, 6, -1), d = run(cgModel, 0, -1), e = run(cgCues, 0, -1);
        const bool okC = c.changes == 0 && c.plan == 6, okD = d.plan != 2 && d.changes <= 1;
        wprintf(L"[content settle] 3D CG animation (clip A) drawn reading 92 %% for 14 s, mid-play, cues only: withheld (20 s needed), %d change(s)  [%ls]\n", c.changes, okC ? L"PASS" : L"FAIL");
        wprintf(L"[content settle] 3D CG animation (clip A) drawn reading 92 %% for 14 s, first decision, image model disagrees: never drawn (plan key %d)  [%ls]\n", d.plan, okD ? L"PASS" : L"FAIL");
        wprintf(L"[content settle] (known gap) 3D CG animation (clip A) drawn reading, first decision, cues only: plan took drawn at %.1f s, ended key %d (5 s rule kept)\n", e.firstT, e.plan);
        // real changes still pass: cues only after 20 s, with the image model agreeing after 10 s
        const Out f = run({ {0, 30, 0.95f, -1} }, 6, -1), h = run({ {0, 30, 0.95f, 0.9f} }, 6, -1);
        const bool okF = f.changes == 1 && f.firstT >= kContentSettleCuesSec - 1 && f.firstT <= kContentSettleCuesSec + 3;
        const bool okH = h.changes == 1 && h.firstT >= kContentSettleModelSec - 1 && h.firstT <= kContentSettleModelSec + 3;
        wprintf(L"[content settle] real change to drawn mid-play: cues only at %.1f s, image model agreeing at %.1f s  [%ls]\n", f.firstT, h.firstT, okF && okH ? L"PASS" : L"FAIL");
        // a mixed span (3 of 10 windows against) is not settled; measuring has nothing to settle
        ContentSettleGate g;
        for (int i = 0; i < 10; ++i) g.Push(2, i % 3 == 0 ? 0.2f : 0.9f, -1);
        const bool mixed = !g.Evaluate(true).settled && g.Evaluate(true).share < kContentSettleShare;
        ContentSettleGate m; for (int i = 0; i < 20; ++i) m.Push(0, 0.5f, -1);
        wprintf(L"[content settle] mixed votes (share %.0f %%) withheld; measuring never settles  [%ls]\n", 100.0 * g.Evaluate(true).share, mixed && !m.Evaluate(true).settled ? L"PASS" : L"FAIL");
    }
    // ---- T5b vendor paths: weak-GPU cold start, the measured card factor, the unlock gates
    wprintf(L"\n[vendor paths] T5b\n");
    {
        int fails = 0;
        auto check = [&](bool ok, const wchar_t* what, const std::wstring& detail = L"") { wprintf(L"  %-74ls [%ls]%ls%ls\n", what, ok ? L"PASS" : L"FAIL", detail.empty() ? L"" : L"  ", detail.c_str()); fails += ok ? 0 : 1; };
        const Source film{ 1920, 1080, 23.976, false, 0.5 };
        // weak GPUs: FSR FG on the cold start, then the speed test decides
        check(IsWeakGpu(kGtx, L"GTX 1060") && IsWeakGpu(kRdna1, L"RX 5700") && IsWeakGpu(kIntel, L"Intel(R) Iris(R) Xe Graphics") && IsWeakGpu(kOtherGpu, L"Qualcomm(R) Adreno(TM) X1-85 GPU")
              && !IsWeakGpu(kIntel, L"Intel(R) Arc(TM) B580 Graphics") && !IsWeakGpu(kRdna3, L"RX 7600") && !IsWeakGpu(kRtx20, L"RTX 2060"), L"IsWeakGpu: GTX, RX 5000, Xe iGPU, Adreno weak; Arc, RX 7000, RTX not");
        Costs cold; cold.card = 6.0;
        const Choice c0 = Decide({}, film, d60, cold, Family(kGtx, L"GTX 1060"));
        check(c0.fgMethod == FgMethod::Fsr && c0.multiplier == 2 && c0.stoppedAt.find(L"cold start") != std::wstring::npos, L"GTX 1060 cold start, 60 Hz: FSR FG 2x (said so)", c0.smootherNote);
        Costs fastPf = cold; fastPf.pfBenched = true; fastPf.pfFirst[0] = 9; fastPf.pfFirst[1] = 12; fastPf.pfFirst[2] = 25; fastPf.pfNext[0] = 7; fastPf.pfNext[1] = 9; fastPf.pfNext[2] = 22;
        ApplyMeasuredCard(fastPf);
        const Choice c1 = Decide({}, film, d60, fastPf, Family(kGtx, L"GTX 1660 SUPER"));
        check(c1.fgMethod == FgMethod::PushFlow && c1.multiplier >= 2 && fastPf.cardMeasured, L"benched, PushFlow fits: PushFlow wins (measured card factor)", std::format(L"{} card {:.2f}", c1.smootherNote, fastPf.card));
        Costs slowPf = cold; slowPf.pfBenched = true; for (int t = 0; t < 3; ++t) { slowPf.pfFirst[t] = 60 + 20 * t; slowPf.pfNext[t] = 50 + 20 * t; }
        ApplyMeasuredCard(slowPf);
        const Choice c2 = Decide({}, film, d60, slowPf, Family(kGtx, L"GTX 1050 Ti"));
        check(c2.fgMethod == FgMethod::Fsr && c2.multiplier == 2, L"benched, PushFlow too slow: FSR FG 2x (by the benchmark)", c2.smootherNote + L" | " + c2.stoppedAt);
        const Choice c3 = Decide({}, film, d60, cold, Family(kIntel, L"Intel(R) Arc(TM) A770 Graphics"));
        check(c3.fgMethod == FgMethod::PushFlow, L"Arc (not weak): PushFlow first on the priors as before", c3.smootherNote);
        Settings forced; forced.fgMethod = FgMethod::PushFlow;
        const Choice c4 = Decide(forced, film, d60, cold, Family(kGtx, L"GTX 1060"));
        check(c4.fgMethod == FgMethod::PushFlow || c4.multiplier < 2, L"the user's method wins over the cold-start order", c4.smootherNote);
        Costs named; named.card = CardFactor(L"RX 7600", kRdna3);
        check(!named.cardMeasured && std::fabs(named.card - 6.0) < 1e-9 && !ApplyMeasuredCard(named), L"no speed test yet: the name table stays (RX 7600 = 6.0)");
        // RTX VSR on GTX 16 through the unlock: Auto picks it when the capability is available, with the GTX VSR prior
        Gpu g16 = Family(kGtx, L"GTX 1660 Ti"); g16.available |= 1u << kCapRtxVsr;
        const Choice c5 = Decide({}, film, d144, cold, g16);
        check(c5.srMethod == Upscaler::Rtx && c5.sr, L"GTX 16 with the Gtx16Vsr capability: RTX VSR", c5.sharperNote);
        // unlock decisions (pure)
        using namespace pmu;
        SelfTest none, pass, fail; pass.known = fail.known = true; pass.passed = true; fail.reason = L"output black";
        auto d1 = DecideUnlock(Unlock::Gtx16Vsr, UnlockMode::Auto, true, L"", none);
        check(!d1.on && d1.runSelfTest, L"Auto, eligible, no result: off, run the self-test", d1.why);
        auto d2 = DecideUnlock(Unlock::Gtx16Vsr, UnlockMode::Auto, true, L"", pass);
        check(d2.on && !d2.runSelfTest, L"Auto, self-test passed: on", d2.why);
        auto d3 = DecideUnlock(Unlock::Gtx16Vsr, UnlockMode::Auto, true, L"", fail);
        check(!d3.on && d3.why.find(L"output black") != std::wstring::npos, L"Auto, self-test failed: off, with the reason", d3.why);
        auto d4 = DecideUnlock(Unlock::Gtx16Vsr, UnlockMode::Off, true, L"", pass, false, L"PUSHMPC_DISABLE_GTX16VSR=1");
        check(!d4.on && d4.why.find(L"PUSHMPC_DISABLE_GTX16VSR") != std::wstring::npos, L"off switch beats a passed self-test", d4.why);
        auto d5 = DecideUnlock(Unlock::Gtx16Vsr, UnlockMode::On, true, L"", fail);
        check(d5.on && d5.why.find(L"FAILED") != std::wstring::npos, L"forced on (tester) even after a failed self-test, and said so", d5.why);
        auto d6 = DecideUnlock(Unlock::ZludaVsr, UnlockMode::Auto, false, L"needs an RX 7000 or RX 9000", pass);
        check(!d6.on && !d6.runSelfTest, L"not eligible: never on, no self-test", d6.why);
        check(EnvName(Unlock::Gtx16Vsr) == L"PUSHMPC_DISABLE_GTX16VSR" && EnvName(Unlock::SubtitleHoldAuto) == L"PUSHMPC_DISABLE_SUBTITLEHOLDAUTO", L"off-switch environment names");
        check(IsTu116(0x10DE, 0x2182) && IsTu117(0x10DE, 0x1F82) && !IsTu116(0x10DE, 0x2684) && IsGtx16(0x10DE, 0x0000, L"NVIDIA GeForce GTX 1660 Ti") && !IsGtx16(0x1002, 0x2182, L"x"),
              L"GTX 16 by device ID (TU116 1660 Ti, TU117 1650) and by name; RTX 4090 not");
        check(HasNvofa(0x10DE, 0x2182, false, L"") && !HasNvofa(0x10DE, 0x1F82, false, L"") && HasNvofa(0x10DE, 0x2684, true, L"") && !HasNvofa(0x10DE, 0x1B80, false, L"GTX 1080"),
              L"NVOFA: TU116 yes, TU117 no, RTX yes, Pascal no");
        check(ZludaEligibleFamily(6) && ZludaEligibleFamily(7) && !ZludaEligibleFamily(8) && !ZludaEligibleFamily(1), L"ZLUDA route: RX 9000 / 7000 only");
        // the self-test cache round trip, on a scratch registry root (HKCU\Software\PushMPC-auto_test, deleted after)
        {
            RegBase() = std::wstring(pm::names::kRegRoot) + L"-auto_test";
            const std::wstring key = SelfTestKey(0x10DE, 0x2182, L"32.0.15.9999");
            WriteSelfTest(Unlock::Gtx16Vsr, key, true, L"auto_test");
            const SelfTest a = ReadSelfTest(Unlock::Gtx16Vsr, key), b = ReadSelfTest(Unlock::Gtx16Vsr, SelfTestKey(0x10DE, 0x2182, L"32.0.15.1"));
            // P340: the community DLSS-G port's self-test is keyed with the port version: a pass stored by 0.4.2 (key without
            // a version, as 0.4.2 wrote it) is not reused under 0.4.3, and the decision says why in plain words
            const std::wstring ak = SelfTestKey(0x10DE, 0x1E07, L"32.0.15.6094"), k043 = PortSelfTestKey(ak, L"0.4.3");
            WriteSelfTest(Unlock::TuringDlssg, ak, true, L"auto_test 0.4.2");
            const SelfTest old42 = ReadSelfTest(Unlock::TuringDlssg, ak), new43 = ReadSelfTest(Unlock::TuringDlssg, k043);
            const std::wstring drop42 = PortSelfTestDropWhy(new43, ak, L"0.4.3");
            const UnlockDecision p43 = DecideUnlock(Unlock::TuringDlssg, UnlockMode::Auto, true, L"", new43);
            WriteSelfTest(Unlock::TuringDlssg, k043, true, L"auto_test 0.4.3");
            const SelfTest same43 = ReadSelfTest(Unlock::TuringDlssg, k043), next44 = ReadSelfTest(Unlock::TuringDlssg, PortSelfTestKey(ak, L"0.4.4"));
            const std::wstring drop43 = PortSelfTestDropWhy(next44, ak, L"0.4.4");
            const std::wstring akDrv = SelfTestKey(0x10DE, 0x1E07, L"32.0.15.60941");   // another driver whose key starts with the old one
            const SelfTest otherDrv = ReadSelfTest(Unlock::TuringDlssg, PortSelfTestKey(akDrv, L"0.4.3"));
            const std::wstring dropDrv = PortSelfTestDropWhy(otherDrv, akDrv, L"0.4.3");
            // P348: the RTX 30 Port backend record (runs, fails, crashes, timing) is keyed with the port version too; the
            // Transfusion record stays per card + driver
            using pmu::DlssgRoute;
            pmu::WriteDlssgRoute(DlssgRoute::Transfusion, ak, { 4, 0, 0, 2.0 });
            pmu::WriteDlssgRoute(DlssgRoute::Port, ak, { 4, 0, 1, 1.0 });   // a crash stored by port 0.4.2 (key without a version)
            std::wstring rs42;
            const pmu::DlssgRouteRecord rT = pmu::ReadDlssgRoute(DlssgRoute::Transfusion, ak), rOld = pmu::ReadDlssgRoute(DlssgRoute::Port, ak);
            const pmu::DlssgRouteRecord rP43 = pmu::ReadDlssgRoute(DlssgRoute::Port, k043, nullptr, &rs42);
            const std::wstring rDrop42 = pmu::PortRouteDropWhy(rs42, k043, ak, L"0.4.3");
            auto routeOf = [&](const pmu::DlssgRouteRecord& port) { pmu::DlssgRouteInputs in; in.portUsable = true; in.portPassed = true; in.transfusion = rT; in.port = port; return pmu::ChooseDlssgRoute(in); };
            const pmu::DlssgRouteChoice cOld = routeOf(rOld), c43 = routeOf(rP43);
            pmu::WriteDlssgRoute(DlssgRoute::Port, k043, { 4, 0, 1, 1.0 });  // a crash stored by port 0.4.3
            std::wstring rs43;
            const pmu::DlssgRouteRecord rP43b = pmu::ReadDlssgRoute(DlssgRoute::Port, k043, nullptr, &rs43);
            const pmu::DlssgRouteChoice c43b = routeOf(rP43b);
            const std::wstring rDrop43 = pmu::PortRouteDropWhy(rs43, k043, ak, L"0.4.3");
            RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(pm::names::kRegRoot) + L"-auto_test").c_str());
            check(rOld.crashes == 1 && cOld.route == DlssgRoute::Transfusion && rP43.runs == 0 && rP43.crashes == 0 && c43.route == DlssgRoute::Port,
                  L"RTX 30 port record (P348): a crash stored by port 0.4.2 does not block 0.4.3 (the port is measured again)", c43.why);
            check(rDrop42.find(L"older port version") != std::wstring::npos && rDrop42.find(L"0.4.3") != std::wstring::npos && rDrop42.find(L"measured again") != std::wstring::npos,
                  L"RTX 30 port record (P348): the dropped 0.4.2 record is said in plain words", rDrop42);
            check(rP43b.crashes == 1 && c43b.route == DlssgRoute::Transfusion && rDrop43.empty(),
                  L"RTX 30 port record (P348): a crash stored by port 0.4.3 is used under 0.4.3 (Transfusion)", c43b.why);
            check(rT.runs == 4 && rT.msPerGen == 2.0, L"RTX 30 Transfusion record (P348): still per card + driver, unchanged");
            check(old42.known && old42.passed && !new43.known && p43.runSelfTest && !p43.on,
                  L"port self-test (P340): a pass stored by port 0.4.2 is not reused under 0.4.3 (Auto runs the self-test again)", p43.why);
            check(drop42.find(L"older port version") != std::wstring::npos && drop42.find(L"0.4.3") != std::wstring::npos && drop42.find(L"runs again") != std::wstring::npos,
                  L"port self-test (P340): the dropped 0.4.2 result is said in plain words", drop42);
            check(same43.known && same43.passed && PortSelfTestDropWhy(same43, ak, L"0.4.3").empty() && !next44.known &&
                  drop43.find(L"port version 0.4.3") != std::wstring::npos && drop43.find(L"0.4.4") != std::wstring::npos,
                  L"port self-test (P340): the same port version reuses its result, the next version tests again and names both", drop43);
            check(!otherDrv.known && dropDrv.empty(), L"port self-test (P340): another driver is just stale (no port-version note)", dropDrv);
            RegBase() = pm::names::kRegRoot;
            check(a.known && a.passed && !b.known, L"self-test cache: same key read back, another driver is stale");
        }
        {   // NVOF FG (T5b item 6): GTX 16 with NVOFA picks it over FSR FG; a GTX 1650 (no NVOFA cap) keeps FSR FG; RTX 20 after PushFlow
            Gpu g1660 = Family(kGtx, L"NVIDIA GeForce GTX 1660 Ti"); g1660.available |= 1u << kCapNvofFg;
            const Choice n1 = Decide({}, film, d60, cold, g1660);
            check(n1.fgMethod == FgMethod::Nvof && n1.multiplier == 2, L"GTX 1660 Ti cold start: NVOF FG 2x (NVIDIA flow hardware + FSR interpolation)", n1.smootherNote);
            const Choice n2 = Decide({}, film, d60, cold, Family(kGtx, L"NVIDIA GeForce GTX 1650"));
            check(n2.fgMethod == FgMethod::Fsr, L"GTX 1650 (no NVOFA): FSR FG", n2.smootherNote);
            Gpu g2060 = Family(kRtx20, L"NVIDIA GeForce RTX 2060"); g2060.available |= 1u << kCapNvofFg;
            Costs slow2060 = cold; slow2060.card = 8.0; slow2060.pfBenched = true; for (int t = 0; t < 3; ++t) { slow2060.pfFirst[t] = 70 + 10 * t; slow2060.pfNext[t] = 60 + 10 * t; }
            const Choice n3 = Decide({}, film, d60, slow2060, g2060);
            check(n3.fgMethod == FgMethod::Nvof, L"RTX 2060, PushFlow measured too slow: NVOF FG (before FSR FG)", n3.smootherNote + L" | " + n3.stoppedAt);
            // RTX 20 with the community DLSS-G port available (self-test passed or pending): DLSS-G first, above 2x where
            // it fits; without the port (kCapDlssg off) the order is unchanged
            Gpu g2080 = Family(kRtx20, L"NVIDIA GeForce RTX 2080 Ti"); g2080.available |= 1u << kCapDlssg;
            const Choice n4 = Decide(Ladder(), film, d144, cold, g2080);
            check(n4.fgMethod == FgMethod::Dlssg && n4.multiplier >= 2, L"RTX 2080 Ti with the DLSS-G port: DLSS-G", n4.smootherNote + L" | " + n4.stoppedAt);
            const Choice n5 = Decide(Ladder(), film, d144, cold, Family(kRtx20, L"NVIDIA GeForce RTX 2080 Ti"));
            check(n5.fgMethod != FgMethod::Dlssg, L"RTX 2080 Ti without the DLSS-G port: not DLSS-G", n5.smootherNote);
            // RTX 30: Transfusion or the community port per open (pmu::ChooseDlssgRoute)
            using pmu::DlssgRoute;
            auto route = [](auto f) { pmu::DlssgRouteInputs in; in.transfusionUsable = true; in.portUsable = true; f(in); return pmu::ChooseDlssgRoute(in); };
            check(route([](auto& in) { in.portUsable = false; in.transfusion.runs = 3; in.transfusion.msPerGen = 2.0; }).route == DlssgRoute::Transfusion, L"RTX 30 without the port: Transfusion");
            check(route([](auto&) {}).route == DlssgRoute::Transfusion, L"RTX 30 with the port, nothing measured: Transfusion (default)");
            check(route([](auto& in) { in.transfusion.runs = 1; in.transfusion.msPerGen = 2.0; }).route == DlssgRoute::Port, L"RTX 30, Transfusion measured, port self-test pending: the port (its self-test)");
            check(route([](auto& in) { in.portPassed = true; in.transfusion.runs = 1; in.transfusion.msPerGen = 2.0; }).route == DlssgRoute::Port, L"RTX 30, port passed but not measured: the port (measuring it)");
            check(route([](auto& in) { in.portPassed = true; in.transfusion = { 4, 0, 0, 2.0 }; in.port = { 4, 0, 0, 1.5 }; }).route == DlssgRoute::Port, L"RTX 30, the port measured cheaper: the port");
            check(route([](auto& in) { in.portPassed = true; in.transfusion = { 4, 0, 0, 1.5 }; in.port = { 4, 0, 0, 2.0 }; }).route == DlssgRoute::Transfusion, L"RTX 30, Transfusion measured cheaper: Transfusion");
            check(route([](auto& in) { in.portPassed = true; in.transfusion = { 4, 0, 0, 2.0 }; in.port = { 4, 0, 0, 1.98 }; }).route == DlssgRoute::Transfusion, L"RTX 30, near tie (< 3 %): Transfusion stays");
            check(route([](auto& in) { in.portPassed = true; in.transfusion = { 4, 0, 0, 2.0 }; in.port = { 4, 0, 1, 1.0 }; }).route == DlssgRoute::Transfusion, L"RTX 30, the port crashed once: Transfusion");
            check(route([](auto& in) { in.portPassed = true; in.transfusion = { 4, 0, 1, 1.0 }; in.port = { 4, 0, 0, 2.0 }; }).route == DlssgRoute::Port, L"RTX 30, Transfusion crashed once: the port");
            check(route([](auto& in) { in.transfusion = { 0, 0, 1, 0 }; }).route == DlssgRoute::Port, L"RTX 30, Transfusion crashed before any measurement: the port's self-test");
            check(route([](auto& in) { in.transfusionUsable = false; }).route == DlssgRoute::Port, L"RTX 30, Transfusion not usable: the port");
            { const auto c = route([](auto& in) { in.portPassed = true; in.wantLite = true; }); check(c.route == DlssgRoute::Port && c.lite, L"RTX 30, FG Lite asked for, port passed: the port with preset C"); }
            { const auto c = route([](auto& in) { in.wantLite = true; }); check(c.route == DlssgRoute::Transfusion && !c.lite, L"RTX 30, FG Lite asked for, port not tested: Transfusion, no Lite"); }
            { const auto c = route([](auto& in) { in.portPassed = true; in.wantLite = true; in.latch = DlssgRoute::Transfusion; }); check(c.route == DlssgRoute::Transfusion && !c.lite, L"RTX 30, process latched to Transfusion: Transfusion even for FG Lite"); }
            check(route([](auto& in) { in.latch = DlssgRoute::Port; in.portPassed = true; in.transfusion = { 4, 0, 0, 1.0 }; in.port = { 4, 0, 0, 3.0 }; }).route == DlssgRoute::Port, L"RTX 30, process latched to the port: the port");
            // FG Lite as an Auto tier: only where pushcore offers it, and only when it reaches a higher multiplier
            {
                Gpu g30 = Family(kRtx30, L"NVIDIA GeForce RTX 3060"); g30.available &= ~(1u << kCapVfg);
                Gpu g30lite = g30; g30lite.available |= 1u << kCapDlssgLite;
                bool liteSeen = false, liteBad = false, liteWithoutCap = false;
                for (double card = 1.0; card <= 40.0; card += 0.5) {
                    Costs k = cold; k.card = card;
                    const Choice std2 = Decide(Ladder(), film, d144, k, g30);
                    const Choice lite2 = Decide(Ladder(), film, d144, k, g30lite);
                    if (std2.fgMethod == FgMethod::Dlssg && std2.fgQuality == kDlssgLiteQ) liteWithoutCap = true;
                    if (lite2.fgMethod == FgMethod::Dlssg && lite2.fgQuality == kDlssgLiteQ) {
                        liteSeen = true;
                        if (!(lite2.multiplier > (std2.fgMethod == FgMethod::Dlssg ? std2.multiplier : 1))) liteBad = true;
                    }
                }
                check(liteSeen && !liteBad, L"RTX 30 with FG Lite: Auto takes it on weaker cards, only for a higher multiplier");
                check(!liteWithoutCap, L"RTX 30 without FG Lite (no port self-test): never FG Lite");
                check(FgKeyOf(FgMethod::Dlssg, kDlssgLiteQ) == kKeyDlssgLite && FgKeyOf(FgMethod::Dlssg, 0) == kKeyDlssg, L"FG Lite has its own learned cost key");
            }
            {   // FSR 4.1 INT8 upscaling: RX 6000 (SDK 2.4.0 / upscaler 4.1.2) gets the same INT8 prior as RX 7000
                Costs k = cold; k.card = 3.0;
                const Source sd{ 1280, 720, 23.976, false, 0.5 };
                const Choice r6 = Decide({}, sd, d144, k, Family(kRdna2, L"AMD Radeon RX 6800 XT"));
                const Choice r7 = Decide({}, sd, d144, k, Family(kRdna3, L"AMD Radeon RX 7800 XT"));
                check(r6.sr == r7.sr && std::abs(r6.predictedMs - r7.predictedMs) < 0.01, L"RX 6000 and RX 7000: the same FSR 4.1 INT8 prior", std::format(L"{:.2f} vs {:.2f} ms", r6.predictedMs, r7.predictedMs));
            }
            {   // HelixSR frame generation (kCapHelixFg): only where pushcore offers it; after PushFlow, before FSR FG; up to 6x
                const Source sd{ 1920, 1080, 23.976, false, 0.5 };
                Costs slow = cold; slow.card = 3.0; slow.pfBenched = true; for (int t = 0; t < 3; ++t) { slow.pfFirst[t] = 90; slow.pfNext[t] = 80; }
                Gpu rx = Family(kRdna2, L"AMD Radeon RX 6600"); Gpu rxH = rx; rxH.available |= 1u << kCapHelixFg;
                const Choice h0 = Decide({}, sd, d144, slow, rx), h1 = Decide({}, sd, d144, slow, rxH);
                check(h0.fgMethod != FgMethod::HelixFg, L"RX 6600 without HelixSR: never HelixSR FG", h0.smootherNote);
                check(h1.fgMethod == FgMethod::HelixFg && h1.multiplier >= 2, L"RX 6600, PushFlow measured too slow, HelixSR offered: HelixSR FG", h1.smootherNote + L" | " + h1.stoppedAt);
                check(h1.multiplier >= h0.multiplier, L"HelixSR FG reaches at least FSR FG's multiplier", std::format(L"{} vs {}", h1.multiplier, h0.multiplier));
                Costs fast = cold; fast.card = 0.5;
                check(Decide({}, sd, d144, fast, rxH).fgMethod == FgMethod::PushFlow, L"RX 6600 where PushFlow fits: PushFlow stays first", L"");
                check(MaxMultiplier(FgMethod::HelixFg) == 6 && FgKeyOf(FgMethod::HelixFg, 1) == kKeyHelixFg && CapOf(FgMethod::HelixFg) == kCapHelixFg, L"HelixSR FG: up to 6x, own cost key, own capability bit");
                check(FgMethodStr(FgMethod::HelixFg) == std::wstring(L"HELIXFG") && int(FgMethod::HelixFg) - 1 == 8, L"HelixSR FG maps to PUSHCORE_FG_HELIXFG (8)");
                // HLX FSR 4 on RX 5000: a higher FSR upscaler prior until measured, only where pushcore offers it
                const Source sd720{ 1280, 720, 23.976, false, 0.5 };
                Gpu r5 = Family(kRdna1, L"AMD Radeon RX 5700 XT"); Gpu r5h = r5; r5h.available |= 1u << kCapHlxFsr4;
                Costs k5 = cold; k5.card = 2.0; k5.pfBenched = true;
                const Choice s0 = Decide({}, sd720, d144, k5, r5), s1 = Decide({}, sd720, d144, k5, r5h);
                check(s0.sr && s1.sr && s1.srMethod == Upscaler::Fsr && s1.predictedMs >= s0.predictedMs, L"RX 5700 XT with HLX FSR 4: FSR upscaling, costed higher until measured",
                      std::format(L"{:.2f} vs {:.2f} ms", s1.predictedMs, s0.predictedMs));
            }
            Settings fm; fm.fgMethod = FgMethod::Nvof;
            check(CoreFgFor(FgMethod::Nvof) == 5u, L"FgMethod::Nvof maps to PUSHCORE_FG_NVOF (5)");
            (void)fm;
        }
        {   // Animation: measured only (ContentDetect's class, else the held-frame share), Off / On, DLSS-G behind PushFlow
            Source s; s.fps = 23.976; Display d; d.refreshHz = 240; Gpu g = Family(kRtx40, L"NVIDIA GeForce RTX 4090"); g.available &= ~(1u << kCapVfg);
            Source held = s; held.heldShare = 0.4; Source hint = s; hint.contentClass = 1; hint.contentConf = 0.8f; Source live = s; live.heldShare = 0.01;
            Source liveHeld = held; liveHeld.contentClass = 3; liveHeld.contentConf = 0.7f;   // held frames on live action (a still shot): the class wins
            Settings off; off.animation = kOff; Settings on; on.animation = 1;
            const Choice a = Decide({}, held, d, {}, g), b = Decide({}, live, d, {}, g), c2 = Decide({}, hint, d, {}, g), e = Decide(off, held, d, {}, g), f = Decide(on, live, d, {}, g);
            const Choice lh = Decide({}, liveHeld, d, {}, g);
            check(!a.animation && !b.animation && c2.animation && !lh.animation && !e.animation && f.animation, L"Animation Auto: the measured class only (held share alone: off until measured); Off / On fixed",
                  a.animNote + L" | " + c2.animNote + L" | " + lh.animNote);
            check(c2.fgMethod == FgMethod::PushFlow && b.fgMethod == FgMethod::Dlssg, L"animation without VFG: PushFlow before DLSS-G (live action keeps DLSS-G)",
                  std::wstring(FgMethodLabel(c2.fgMethod)) + L" / " + FgMethodLabel(b.fgMethod));
            // round 5: the animation mode (Auto = Full until the verdict; the user's choice for the show; the setting)
            Source tv = hint; Source picked = hint; picked.showChoice = 1;
            Settings cam; cam.animMode = 1; Settings noTrans; noTrans.holdTransients = kOff;
            const Choice m1 = Decide({}, tv, d, {}, g), m2 = Decide({}, picked, d, {}, g), m3 = Decide(cam, picked, d, {}, g), m4 = Decide(noTrans, live, d, {}, g), m5 = Decide({}, live, d, {}, g);
            check(m1.animMode == 0 && m2.animMode == 1 && m3.animMode == 1, L"animation mode: Auto = Full until the verdict, the user's choice for a show is kept, the setting wins", m1.animModeNote + L" | " + m2.animModeNote);
            // P51 (the user's decision 2026-12-03): flash / impact protection is off in Auto; HoldTransients = On restores the
            // P40 holds exactly (transients + the live bit, on animation and on live action), the other bits unchanged
            Settings fpOn; fpOn.holdTransients = 1;
            const Choice m7 = Decide(fpOn, tv, d, {}, g), m8 = Decide(fpOn, live, d, {}, g);
            check(!(m1.holdFlags & 9u) && !(m5.holdFlags & 9u) && !(m5.holdFlags & 2) && m4.holdFlags == 0 && (m7.holdFlags & 9u) == 9u && (m8.holdFlags & 9u) == 9u
                  && (m7.holdFlags & ~9u) == m1.holdFlags && (m8.holdFlags & ~9u) == m5.holdFlags,
                  L"holds: flash / impact protection off in Auto; On turns it on for every video (also live action), nothing else changes",
                  std::to_wstring(m1.holdFlags) + L" / " + std::to_wstring(m5.holdFlags) + L" / On " + std::to_wstring(m7.holdFlags) + L" / " + std::to_wstring(m8.holdFlags));
            // P55 (the user's decision 2026-12-03 "separate switch, keep on"): Pop-in protection (HoldUnexplained, bit 64) is its
            // own switch, on in Auto on animation (not on live action: no hold compose there); Flash protection Off keeps it; Off drops it alone
            Settings popOff; popOff.holdUnexplained = kOff; Settings popOn; popOn.holdUnexplained = 1;
            Settings popOffFp; popOffFp.holdUnexplained = kOff; popOffFp.holdTransients = 1;
            const Choice q1 = Decide(popOff, tv, d, {}, g), q2 = Decide(popOn, tv, d, {}, g), q3 = Decide(popOffFp, tv, d, {}, g), q4 = Decide(noTrans, tv, d, {}, g);
            check((m1.holdFlags & 64u) && !(m5.holdFlags & 64u) && !(m4.holdFlags & 64u) && (m7.holdFlags & 64u) && !(q1.holdFlags & 64u) && q1.holdFlags == (m1.holdFlags & ~64u)
                  && q2.holdFlags == m1.holdFlags && (q3.holdFlags & 9u) == 9u && !(q3.holdFlags & 64u) && (q4.holdFlags & 64u) && !(q4.holdFlags & 9u),
                  L"pop-in protection: on in Auto on animation (off on live action), kept with Flash protection Off, its own Off removes only it",
                  std::to_wstring(m1.holdFlags) + L" / off " + std::to_wstring(q1.holdFlags) + L" / on " + std::to_wstring(q2.holdFlags) + L" / off+flash " + std::to_wstring(q3.holdFlags));
            // P27: line-art protection is off in Auto (it garbled characters moving against the camera); LineArt = On keeps it
            Settings lineOn; lineOn.lineArt = 1;
            const Choice m6 = Decide(lineOn, tv, d, {}, g);
            check(!(m1.holdFlags & 2) && (m1.holdFlags & 4) && (m6.holdFlags & 2) && (m6.holdFlags & 4),
                  L"line art: off in Auto on animation (the sign hold stays on); LineArt = On turns it on", std::to_wstring(m1.holdFlags) + L" / " + std::to_wstring(m6.holdFlags));
            check(ShowKeyFor(L"media/Show/Season 1/e01.mkv") == ShowKeyFor(L"Media/show/season 2/e05.mkv") && ShowKeyFor(L"media/Show/S01/e01.mkv") == ShowKeyFor(L"media/Show/e09.mkv")
                  && ShowKeyFor(L"media/Show/e01.mkv") != ShowKeyFor(L"media/Other/e01.mkv") && ShowKeyFor(L"media/Show/e01.mkv").size() == 16,
                  L"show key: one per series folder (season folders folded, case-insensitive), a 16-digit hash", ShowKeyFor(L"media/Show/e01.mkv"));
            // round 5 (item 4): sign hold on animation. Round 11 (the user's "Allow the multiplier to drop"): line art and
            // the sign hold stay on and the multiplier drops to the highest that fits with them; they go only where with
            // them no frame generation would fit at all (on a slower card)
            {
                bool kept = false, keptOk = true, gone = false, goneOk = true, dfltOk = true; std::wstring dfltWhy;
                Settings noLine; noLine.lineArt = kOff;
                for (double card = 1.0; card < 40.0 && !(kept && gone); card += 0.05) {
                    Costs cc; cc.card = card;
                    const Choice with = Decide(lineOn, tv, d, cc, g), bare = Decide(noLine, tv, d, cc, g);   // P27: line art pinned on
                    if (!kept && with.animModeNote.find(L"line art and sign hold kept at") != std::wstring::npos) {
                        kept = true; keptOk = (with.holdFlags & 6u) == 6u && with.multiplier >= 2 && with.multiplier < bare.multiplier && with.predictedMs <= with.budgetMs;
                    }
                    if (!gone && with.animModeNote.find(L"no frame generation would fit") != std::wstring::npos) {
                        gone = true; goneOk = !(with.holdFlags & 6u) && with.multiplier >= 2 && with.multiplier == bare.multiplier;
                    }
                    if (with.multiplier < bare.multiplier && !(with.holdFlags & 6u)) keptOk = false;   // never the old order
                    const Choice dflt = Decide({}, tv, d, cc, g);   // P27: the default (line art off, sign hold on): never line art; it fits; frame generation wherever it fits without the holds (Prefer visuals may spend the freed time on quality, not on the multiplier)
                    if ((dflt.holdFlags & 2u) || (dflt.multiplier >= 2 && dflt.predictedMs > dflt.budgetMs) || (bare.multiplier >= 2 && dflt.multiplier < 2)) { if (dfltOk) dfltWhy = std::format(L"card {:.2f}: default {}x holds {} [{}] vs line art on {}x holds {} [{}]", card, dflt.multiplier, dflt.holdFlags, dflt.animModeNote, with.multiplier, with.holdFlags, with.animModeNote); dfltOk = false; }
                }
                check((m1.holdFlags & 4) && !(m5.holdFlags & 4) && kept && keptOk && gone && goneOk,
                      L"sign hold Auto on animation only; line art + sign hold kept and the multiplier lowered (decision 8); off only where with them no frame generation fits",
                      std::format(L"holds {} kept {}/{} gone {}/{}", m1.holdFlags, kept, keptOk, gone, goneOk));
                check(dfltOk, L"Auto default on animation (P27): no line art at any card speed; the plan fits; frame generation wherever it fits without the holds", dfltWhy);
            }
            // round 5 (item 5): deband Auto on 8-bit animation whatever the bitrate (anime preset; Low from Blu-ray class);
            // live action keeps the bitrate rule; 10-bit animation stays off
            Source an = hint; an.bppEq = 0.3; Source anBd = hint; anBd.bppEq = 0.6; Source lv = live; lv.bppEq = 0.3; Source an10 = an; an10.tenBit = true;
            const Choice d1 = Decide({}, an, d, {}, g), d2 = Decide({}, anBd, d, {}, g), d3 = Decide({}, lv, d, {}, g), d4 = Decide({}, an10, d, {}, g);
            check(d1.deband && d1.debandStrength == 3 && d2.deband && d2.debandStrength == 0 && !d3.deband && !d4.deband,
                  L"deband Auto: 8-bit animation on at any bitrate (anime preset, Low from 0.5 bpp), live action by bitrate, 10-bit off",
                  d1.debandNote + L" | " + d2.debandNote + L" | " + d3.debandNote + L" | " + d4.debandNote);
        }
        {   // Subtitle Hold: Auto = 2 (gated) when the core gates it and the unlock is not off; Off / On stay manual
            Settings a; Settings off; off.subtitleHold = kOff; Settings on; on.subtitleHold = 1;
            check(SubtitleHoldValue(a, true, true) == 2 && SubtitleHoldValue(a, false, true) == 0 && SubtitleHoldValue(a, true, false) == 0
                  && SubtitleHoldValue(off, true, true) == 0 && SubtitleHoldValue(on, false, false) == 1, L"Subtitle Hold: Auto gated (2) only with the core's gate and the unlock on; Off/On manual");
            Settings hon; hon.hudLock = 1; Settings hoff; hoff.hudLock = kOff;
            check(a.hudLock == kAuto && HudLockValue(a, true) == 2 && HudLockValue(a, false) == 0 && HudLockValue(hon, true) == 1 && HudLockValue(hon, false) == 0
                  && HudLockValue(hoff, true) == 0, L"Steady logos (HUD Lock): Auto by default and gated (2) only with the core's gate; On 1, Off 0");
        }
        {   // R10 part 1 (P392): film-grain removal settings plumbing (no pass acts on it yet)
            // ABI: the new tail sits after hudLock, its own size define, a smaller struct keeps the older sizes
            check(offsetof(PushCoreSettings, grainRemoval) == PUSHCORE_SETTINGS_SIZE_HUD_LOCK && offsetof(PushCoreSettings, extMask) == PUSHCORE_SETTINGS_SIZE_GRAIN
                  && PUSHCORE_SETTINGS_SIZE_HUD_LOCK == 120u && PUSHCORE_SETTINGS_SIZE_GRAIN == 128u && PUSHCORE_GRAIN_STRENGTH_DEFAULT == 0.8f,
                  L"grain removal ABI: grainRemoval / grainStrength appended after hudLock (120 -> 128 bytes), default strength 0.8");
            // the second feature word: its own bit space, bit 15 of the first word stays free for the NR dials
            check(PUSHCORE_FEATURE2_GRAIN == 1u && (PUSHCORE_FEATURE2_GRAIN & (1u << 15)) == 0,
                  L"grain removal feature: PUSHCORE_FEATURE2_GRAIN in pushcore_features2 (bit 15 of pushcore_features untouched)");
            // settings default + Auto presets: Auto (on while the meter has evidence) in both presets; a pinned value wins
            Settings g; Settings gs; gs.preset = AutoPreset::Smoothness; Settings gon; gon.grainRemoval = 1; Settings goff; goff.grainRemoval = kOff;
            Settings gonS = gon; gonS.preset = AutoPreset::Smoothness; Settings goffS = goff; goffS.preset = AutoPreset::Smoothness;
            check(g.grainRemoval == kAuto && g.grainStrength == 0.8 && GrainRemovalValue(g, AutoPreset::Visuals) == 2 && GrainRemovalValue(gs, AutoPreset::Smoothness) == 2
                  && GrainRemovalValue(gon, AutoPreset::Visuals) == 1 && GrainRemovalValue(gonS, AutoPreset::Smoothness) == 1
                  && GrainRemovalValue(goff, AutoPreset::Visuals) == 0 && GrainRemovalValue(goffS, AutoPreset::Smoothness) == 0,
                  L"grain removal Auto presets: default Auto (2) in Prefer visuals and Prefer smoothness; pinned On 1 / Off 0 win in both");
            const Source gsrc{ 1920, 1040, 23.976, false, 0.5 };
            const Choice gv = Decide(g, gsrc, d4k, {}, {}), gsm = Decide(gs, gsrc, d4k, {}, {}), gpin = Decide(goffS, gsrc, d4k, {}, {});
            check(gv.grainRemoval == 2 && gsm.grainRemoval == 2 && gpin.grainRemoval == 0 && gv.grainStrength == 0.8 && !gv.grainNote.empty(),
                  L"grain removal through Decide: Auto 2 in both presets, pinned Off 0, strength 0.8, a note", gv.grainNote + L" | " + gpin.grainNote);
            // registry round trip (string form, no registry write): Auto / Off / On and the strength survive, junk falls back
            check(ParseOnOff(OnOffStr(kAuto), kAuto) == kAuto && ParseOnOff(OnOffStr(kOff), kAuto) == kOff && ParseOnOff(OnOffStr(1), kAuto) == 1
                  && ParseOnOff(L"", kAuto) == kAuto && GrainStrengthStr(0.8) == L"0.80" && ParseGrainStrength(GrainStrengthStr(0.65)) == 0.65
                  && ParseGrainStrength(L"") == 0.8 && ParseGrainStrength(L"junk") == 0.8 && ParseGrainStrength(L"5") == 0.8 && ParseGrainStrength(L"0") == 0.8,
                  L"grain removal registry values: GrainRemoval Auto/Off/On and GrainStrength round-trip; empty, junk or out of range = 0.8");
        }
        {   // P405 E-ABI: the extMask block (pushmpc/eabi_settings.h is the rule pushcore applies in buildFromPushMpc)
            namespace ea = pushmpc::eabi;
            check(offsetof(PushCoreSettings, extMask) == PUSHCORE_SETTINGS_SIZE_GRAIN && offsetof(PushCoreSettings, nrIntensity) == PUSHCORE_SETTINGS_SIZE_EABI
                  && PUSHCORE_SETTINGS_SIZE_GRAIN == 128u && PUSHCORE_SETTINGS_SIZE_EABI == 192u
                  && PUSHCORE_FEATURE2_EABI == 2u && (PUSHCORE_FEATURE2_EABI & PUSHCORE_FEATURE2_GRAIN) == 0 && (PUSHCORE_EXT_ALL & 2047u) == 2047u,
                  L"E-ABI layout: block after grainStrength (128 -> 192 bytes), FEATURE2 bit 1, 11 EXT bits");
            // mask 0 (zero-init caller, or garbage in the fields): no engine field set, every value as today
            PushCoreSettings z{}; z.structSize = sizeof(PushCoreSettings);
            PushCoreSettings junk = z; junk.vfgFlowRes = 720; junk.vsrStrength = 10; junk.smartSr = 1; junk.deblur = 2; junk.nisSharpness = 90; junk.fgGuards = 3; junk.hudProtect = 1; junk.videoDenoise = 1; junk.vfgMixed = 3;
            const ea::Resolved r0 = ea::Resolve(z, true, true, false), rj = ea::Resolve(junk, true, true, false);
            auto today = [](const ea::Resolved& r) { return r.mask == 0 && r.vfgFlowRes == 540 && r.vfgHighFlowRes == 540 && r.vfgQualityCap == 2 && !r.fastFallback && r.vsrStrength == 100
                && !r.smartSr && r.deblurTier == 0 && r.fsrSharpness == 0 && r.nisSharpness == 25 && !r.antiFlicker && !r.borderGuard && r.hudProtect == 0 && !r.videoDenoise; };
            check(today(r0) && today(rj), L"E-ABI extMask 0: nothing applied, values as today (fields without their bit ignored)");
            // an older caller (struct up to the grain fields, or a partial block): its bits are dropped
            check(ea::ClampMask(PUSHCORE_EXT_ALL, PUSHCORE_SETTINGS_SIZE_GRAIN) == 0 && ea::ClampMask(PUSHCORE_EXT_ALL, PUSHCORE_SETTINGS_SIZE_HUD_LOCK) == 0
                  && ea::ClampMask(PUSHCORE_EXT_ALL | 0x80000000u, PUSHCORE_SETTINGS_SIZE_EABI) == (PUSHCORE_EXT_ALL & ~PUSHCORE_EXT_NR_DIALS)
                  && ea::ClampMask(PUSHCORE_EXT_ALL, uint32_t(offsetof(PushCoreSettings, vfgMixed))) == (PUSHCORE_EXT_VFG_FLOW | PUSHCORE_EXT_VFG_HIGH_FLOW),
                  L"E-ABI copy rule: a struct before the block = mask 0; a partial block keeps only the bits its size covers; unknown bits dropped");
            // each bit reaches its field
            auto one = [&](uint32_t bit, auto set) { PushCoreSettings p = z; p.extMask = bit; set(p); return ea::Resolve(p, true, true, false); };
            const ea::Resolved f1 = one(PUSHCORE_EXT_VFG_FLOW, [](PushCoreSettings& p) { p.vfgFlowRes = 720; });
            const ea::Resolved f1bad = one(PUSHCORE_EXT_VFG_FLOW, [](PushCoreSettings& p) { p.vfgFlowRes = 700; });
            const ea::Resolved f2 = one(PUSHCORE_EXT_VFG_HIGH_FLOW, [](PushCoreSettings& p) { p.vfgHighFlowRes = 448; });
            const ea::Resolved f3 = one(PUSHCORE_EXT_VFG_MIXED, [](PushCoreSettings& p) { p.vfgMixed = 3; });
            const ea::Resolved f4 = one(PUSHCORE_EXT_VSR_STRENGTH, [](PushCoreSettings& p) { p.vsrStrength = 60; });
            const ea::Resolved f5 = one(PUSHCORE_EXT_SMART_SR, [](PushCoreSettings& p) { p.smartSr = 1; });
            const ea::Resolved f6 = one(PUSHCORE_EXT_DEBLUR, [](PushCoreSettings& p) { p.deblur = 3; });
            const ea::Resolved f7 = one(PUSHCORE_EXT_FSR_RCAS, [](PushCoreSettings& p) { p.fsrSharpness = 150; });
            const ea::Resolved f8 = one(PUSHCORE_EXT_NIS_SHARP, [](PushCoreSettings& p) { p.nisSharpness = 40; });
            const ea::Resolved f9 = one(PUSHCORE_EXT_FG_GUARDS, [](PushCoreSettings& p) { p.fgGuards = 2; });
            const ea::Resolved f10 = one(PUSHCORE_EXT_HUD_PROTECT, [](PushCoreSettings& p) { p.hudProtect = 2; });
            const ea::Resolved f11 = one(PUSHCORE_EXT_VIDEO_DENOISE, [](PushCoreSettings& p) { p.videoDenoise = 1; });
            check(f1.mask == PUSHCORE_EXT_VFG_FLOW && f1.vfgFlowRes == 720 && f1bad.mask == 0 && f1bad.vfgFlowRes == 540
                  && f2.mask == PUSHCORE_EXT_VFG_HIGH_FLOW && f2.vfgHighFlowRes == 448 && f2.vfgFlowRes == 540
                  && f3.mask == PUSHCORE_EXT_VFG_MIXED && f3.vfgQualityCap == 5 && f3.fastFallback
                  && f4.mask == PUSHCORE_EXT_VSR_STRENGTH && f4.vsrStrength == 60 && f5.mask == PUSHCORE_EXT_SMART_SR && f5.smartSr
                  && f6.mask == PUSHCORE_EXT_DEBLUR && f6.deblurTier == 3 && f7.mask == PUSHCORE_EXT_FSR_RCAS && f7.fsrSharpness == 100
                  && f8.mask == PUSHCORE_EXT_NIS_SHARP && f8.nisSharpness == 40 && f9.mask == PUSHCORE_EXT_FG_GUARDS && f9.borderGuard && !f9.antiFlicker
                  && f10.mask == PUSHCORE_EXT_HUD_PROTECT && f10.hudProtect == 2 && f11.mask == PUSHCORE_EXT_VIDEO_DENOISE && f11.videoDenoise,
                  L"E-ABI each bit reaches its field (flow 720 / high 448 / mixed cap 5 + fast fallback / VSR 60 / Smart SR / deblur 3 / RCAS 150->100 / NIS 40 / border guard / HUD Regions / denoise)");
            // the gates: Smart SR / deblur only for RTX VSR on a real NVIDIA GPU; deblur not when an upscale is needed; mixed tiers VFG only
            PushCoreSettings g = z; g.extMask = PUSHCORE_EXT_SMART_SR | PUSHCORE_EXT_DEBLUR | PUSHCORE_EXT_VFG_MIXED; g.smartSr = 1; g.deblur = 2; g.vfgMixed = 1;
            const ea::Resolved notRtx = ea::Resolve(g, false, true, false), up = ea::Resolve(g, true, true, true), pf = ea::Resolve(g, true, false, false);
            check(!notRtx.smartSr && notRtx.deblurTier == 0 && (notRtx.mask & (PUSHCORE_EXT_SMART_SR | PUSHCORE_EXT_DEBLUR)) == 0
                  && up.smartSr && up.deblurTier == 0 && (up.mask & PUSHCORE_EXT_DEBLUR) == 0 && pf.vfgQualityCap == 2 && notRtx.vfgQualityCap == 5,
                  L"E-ABI gates: Smart SR / deblur off unless RTX VSR on NVIDIA (ZLUDA / anime / other SR); deblur off when upscaling; mixed tiers VFG only");
        }
        {   // W2 NR dials (PUSHCORE_EXT_NR_DIALS; pushmpc/eabi_settings.h ResolveNr is what buildFromPushMpc copies into the engine)
            namespace ea = pushmpc::eabi;
            check(sizeof(PushCoreSettings) == PUSHCORE_SETTINGS_SIZE_NR && PUSHCORE_SETTINGS_SIZE_NR == 224u && offsetof(PushCoreSettings, nrModel) + 4 == 224u
                  && PUSHCORE_EXT_NR_DIALS == 2048u && PUSHCORE_EXT_ALL == 4095u && PUSHCORE_FEATURE2_NR_DIALS == 4u
                  && (PUSHCORE_FEATURE2_NR_DIALS & (PUSHCORE_FEATURE2_GRAIN | PUSHCORE_FEATURE2_EABI)) == 0
                  && int(PUSHCORE_NR_SIZE_NATIVE) == kNrSizeNative && PUSHCORE_NR_SIZE_REALTIME == 0u,
                  L"NR dials layout: 8 fields after extReserved (192 -> 224 bytes), EXT bit 2048 (all 4095), FEATURE2 bit 2; Native size = pm::kNrSizeNative = 1");
            check(ea::ClampMask(PUSHCORE_EXT_NR_DIALS, PUSHCORE_SETTINGS_SIZE_EABI) == 0 && ea::ClampMask(PUSHCORE_EXT_NR_DIALS, PUSHCORE_SETTINGS_SIZE_NR - 4) == 0
                  && ea::ClampMask(PUSHCORE_EXT_ALL | 0x80000000u, PUSHCORE_SETTINGS_SIZE_NR) == PUSHCORE_EXT_ALL,
                  L"NR dials copy rule: a 192-byte (or partial) struct never turns the dials on; a full struct keeps every bit");
            // a preset's dials as the filter will fill them (W3), through the helper
            auto fill = [](const NrDials& d) {
                PushCoreSettings p{}; p.structSize = sizeof(p); p.nr = 1; p.extMask = PUSHCORE_EXT_NR_DIALS;
                p.nrIntensity = d.intensity; p.nrTone = d.tone; p.nrStructure = d.structure; p.nrSkin = d.skin; p.nrResidualTotal = d.residual;
                p.nrStyle = uint32_t(d.style); p.nrAutoMask = uint32_t(d.autoMask); p.nrTemporal = d.temporal ? 1u : 0u; p.nrSize = uint32_t(d.size); p.nrModel = d.modelB ? 0u : 1u;
                return p;
            };
            const NrPreset presets[] = { NrPreset::Subtle, NrPreset::Balanced, NrPreset::Transformative, NrPreset::Maximum };
            const wchar_t* names[] = { L"Subtle", L"Balanced", L"Transformative", L"Maximum" };
            for (int i = 0; i < 4; ++i) {
                const NrDials d = NrPresetDials(presets[i]);
                const ea::NrResolved r = ea::ResolveNr(fill(d));
                check(r.dials && r.bad == 0 && r.intensity == d.intensity && r.tone == d.tone && r.structure == d.structure && r.skin == d.skin
                      && r.residual == d.residual && r.style == d.style && r.autoMask == d.autoMask && r.temporal == d.temporal && int(r.size) == d.size
                      && r.performance == d.modelB && r.size == PUSHCORE_NR_SIZE_NATIVE && r.temporal && r.performance,
                      L"NR dials known answer: the preset reaches the engine fields exactly (every dial; temporal on, Native, model B)", names[i]);
            }
            // extMask 0 (today's callers): tone / structure as before (0..1 else 1), every other engine value the default, whatever the new fields hold
            PushCoreSettings o{}; o.structSize = sizeof(o); o.nr = 1; o.nrTone = 0.4f; o.nrStructure = 0.5f;
            o.nrIntensity = 0.2f; o.nrSkin = 1.5f; o.nrResidualTotal = 3.0f; o.nrStyle = 2; o.nrAutoMask = 1; o.nrTemporal = 1; o.nrSize = 1; o.nrModel = 1;
            PushCoreSettings o2 = o; o2.nrTone = 1.5f; o2.nrStructure = std::nanf("");
            const ea::NrResolved q = ea::ResolveNr(o), q2 = ea::ResolveNr(o2);
            auto defaults = [](const ea::NrResolved& r) { return !r.dials && r.bad == 0 && r.intensity == 1 && r.skin == -1 && r.residual == 1 && r.style == 0
                && r.autoMask == 0 && !r.temporal && r.size == PUSHCORE_NR_SIZE_REALTIME && r.performance; };
            check(defaults(q) && q.tone == 0.4f && q.structure == 0.5f && defaults(q2) && q2.tone == 1 && q2.structure == 1,
                  L"NR dials extMask 0: tone/structure as before (1.5 / NaN -> 1), every other NR value the engine default (new fields ignored)");
            // out of range per field: that field the engine default + its bad bit, the others kept, never a failure
            auto bad = [&](auto set) { PushCoreSettings p = fill(NrPresetDials(NrPreset::Maximum)); set(p); return ea::ResolveNr(p); };
            const ea::NrResolved b1 = bad([](PushCoreSettings& p) { p.nrIntensity = 1.5f; }), b1n = bad([](PushCoreSettings& p) { p.nrIntensity = std::nanf(""); });
            const ea::NrResolved b2 = bad([](PushCoreSettings& p) { p.nrSkin = -0.5f; }), b2h = bad([](PushCoreSettings& p) { p.nrSkin = 2.5f; }), b2off = bad([](PushCoreSettings& p) { p.nrSkin = -1.0f; });
            const ea::NrResolved b3 = bad([](PushCoreSettings& p) { p.nrResidualTotal = 5.5f; }), b3top = bad([](PushCoreSettings& p) { p.nrResidualTotal = 5.0f; });
            const ea::NrResolved b4 = bad([](PushCoreSettings& p) { p.nrStyle = 3; }), b5 = bad([](PushCoreSettings& p) { p.nrAutoMask = 2; });
            const ea::NrResolved b6 = bad([](PushCoreSettings& p) { p.nrTemporal = 2; }), b7 = bad([](PushCoreSettings& p) { p.nrSize = 7; });
            const ea::NrResolved b7m = bad([](PushCoreSettings& p) { p.nrSize = 150; }), b7lo = bad([](PushCoreSettings& p) { p.nrSize = 124; }), b8 = bad([](PushCoreSettings& p) { p.nrModel = 2; });
            const ea::NrResolved bt = bad([](PushCoreSettings& p) { p.nrTone = 2.0f; });
            check(b1.bad == ea::NrBadIntensity && b1.intensity == 1 && b1.skin == 0.5f && b1n.bad == ea::NrBadIntensity && b1n.intensity == 1
                  && b2.bad == ea::NrBadSkin && b2.skin == -1 && b2h.bad == ea::NrBadSkin && b2off.bad == 0 && b2off.skin == -1
                  && b3.bad == ea::NrBadResidual && b3.residual == 1 && b3top.bad == 0 && b3top.residual == 5
                  && b4.bad == ea::NrBadStyle && b4.style == 0 && b5.bad == ea::NrBadAutoMask && b5.autoMask == 0
                  && b6.bad == ea::NrBadTemporal && !b6.temporal && b7.bad == ea::NrBadSize && b7.size == PUSHCORE_NR_SIZE_REALTIME
                  && b7m.bad == 0 && b7m.size == 150 && b7lo.bad == ea::NrBadSize && b8.bad == ea::NrBadModel && b8.performance
                  && bt.bad == 0 && bt.tone == 1 && bt.dials && b8.residual == 1.3f && b8.intensity == 1,
                  L"NR dials out of range: each field falls back to its engine default with its bit (intensity 1.5/NaN, skin -0.5/2.5, residual 5.5, style 3, mask 2, temporal 2, size 7/124, model 2); edges -1 / 5 / 150 kept; tone 2 -> 1");
        }
        {   // NVIDIA VFG up to 16x (8x in the SDK multiplier mode, above in its timestep mode), the usual rules
            const Source clipA{ 1920, 1040, 23.976, false, 0.5 }, low15{ 1920, 1040, 15.0, false, 0.5 };
            const Display w240 = d4k, vrr240 = d4kVrr;
            const Display w480{ L"4K 480", 480.0, 3840, 2160, false };
            const Choice a = Decide(Ladder(), clipA, w240, {}, {}), b = Decide(Ladder(), clipA, vrr240, {}, {});
            check(a.multiplier == 10 && CadenceEven(w240.refreshHz, 23.976 * a.multiplier), L"VFG16: clip A, 240 Hz fixed (windowed): 10x, one new frame per refresh", a.smootherNote + L" | " + a.stoppedAt);
            check(b.multiplier == 10, L"VFG16: clip A, 240 Hz VRR (fullscreen): 10x (11x would pass the refresh)", b.smootherNote + L" | " + b.stoppedAt);
            const Choice c15 = Decide(Ladder(), low15, w240, {}, {});
            check(c15.multiplier == 16, L"VFG16: a 15 fps source on 240 Hz: 16x (240 fps)", c15.smootherNote + L" | " + c15.stoppedAt);
            const Choice c480 = Decide(Ladder(), clipA, w480, {}, {});
            check(c480.multiplier >= 10 && c480.multiplier <= 16 && c480.predictedMs <= c480.budgetMs, L"VFG16: 480 Hz: above 8x within the GPU budget", c480.smootherNote + L" | " + c480.stoppedAt);
            Settings f16; f16.preset = AutoPreset::Smoothness; f16.smoother = 16; Settings f12; f12.preset = AutoPreset::Smoothness; f12.smoother = 12;
            check(Decide(f16, clipA, w240, {}, {}).multiplier == 16, L"VFG16: Smoother 16x is honoured with VFG");
            Settings pf16 = f16; pf16.fgMethod = FgMethod::PushFlow;
            check(Decide(pf16, clipA, w240, {}, {}).multiplier == 16, L"PushFlow16: Smoother 16x with PushFlow is honoured (flow once above 4x)");
            PushFlowCeiling() = 4;   // an older core (no PUSHCORE_FEATURE_PUSHFLOW16)
            const int pfOld = Decide(pf16, clipA, w240, {}, {}).multiplier;
            PushFlowCeiling() = 16;
            check(pfOld == 4, L"PushFlow16: a core without it: Smoother 16x with PushFlow stops at 4x", std::format(L"{}x", pfOld));
            check(ParseChoice(L"16", 2, kMaxSmoother, kAuto) == 16 && ParseChoice(L"17", 2, kMaxSmoother, kAuto) == kAuto, L"VFG16: the Smoother setting reads 2..16");
            const Costs c0{};
            check(FgPrior(c0, FgMethod::Vfg, 1, 16, 1.0) > FgPrior(c0, FgMethod::Vfg, 1, 10, 1.0) && FgPrior(c0, FgMethod::Vfg, 1, 10, 1.0) > FgPrior(c0, FgMethod::Vfg, 1, 8, 1.0),
                  L"VFG16: the cost grows with the multiplier above 8x");
            // PushFlow above 4x: flow once, one network run per pair and a rebuild per further frame
            check(FgPrior(c0, FgMethod::PushFlow, 1, 5, 1.0) < FgPrior(c0, FgMethod::PushFlow, 1, 4, 1.0)
                  && FgPrior(c0, FgMethod::PushFlow, 1, 16, 1.0) > FgPrior(c0, FgMethod::PushFlow, 1, 10, 1.0)
                  && std::fabs(FgPrior(c0, FgMethod::PushFlow, 1, 10, 1.0) - (c0.pfFirst[1] + 8 * c0.pfRebuild[1]) * c0.card) < 1e-9,
                  L"PushFlow16: above 4x the cost is the first frame plus a rebuild per further frame");
            Costs pfMeasured = c0; pfMeasured.pfBenched = pfMeasured.pfRebuildBenched = true; pfMeasured.pfRebuild[1] = 0.5;
            Costs pfOldBench = pfMeasured; pfOldBench.pfRebuildBenched = false; pfOldBench.card = 2.0;
            check(std::fabs(FgPrior(pfOldBench, FgMethod::PushFlow, 1, 6, 1.0) - (c0.pfFirst[1] + 4 * 0.5 * 2.0)) < 1e-9,
                  L"PushFlow16: a speed test without the rebuild scales the rebuild prior by the card");
            const Choice rx = Decide(Ladder(), clipA, w240, pfMeasured, Family(kRdna3, L"AMD Radeon RX 7900 XTX"));
            check(rx.fgMethod == FgMethod::PushFlow && rx.multiplier > 4 && rx.predictedMs <= rx.budgetMs,
                  L"PushFlow16: Radeon, clip A on 240 Hz: PushFlow above 4x (flow once)", rx.smootherNote + L" | " + rx.stoppedAt);
            VfgCeiling() = 8;   // an older core (no PUSHCORE_FEATURE_VFG16)
            const Choice o1 = Decide(Ladder(), clipA, w240, {}, {}), o2 = Decide(Ladder(), clipA, vrr240, {}, {}), o3 = Decide(f12, clipA, w240, {}, {});
            VfgCeiling() = 16;
            check(o1.multiplier == 5 && o2.multiplier == 8 && o3.multiplier == 8, L"VFG16: a core without 16x: 5x windowed, 8x VRR, Smoother 12x stops at 8x",
                  std::format(L"{}x / {}x / {}x", o1.multiplier, o2.multiplier, o3.multiplier));
        }
        {   // the renderer's work per shown frame (ShowCost), HDR to SDR Auto, and the fixed-refresh spare (windowed 10x at the budget edge)
            const Source dd{ 3840, 2160, 23.976, true, 0.188, true };   // a 4K HDR10 web episode (not low bitrate)
            const Display w240 = d4k, vrr240 = d4kVrr;
            Display hdrOn = d4k; hdrOn.hdr = true;
            const Costs c0{};
            check(std::fabs(ShowCost(c0, w240, true, false, 10, 1.0, 1.0) - 10 * (c0.rendererTm4k + c0.compose4k)) < 1e-9
                  && std::fabs(ShowCost(c0, vrr240, true, true, 10, 1.0, 1.0) - c0.coreTm4k) < 1e-9 && ShowCost(c0, vrr240, false, false, 10, 1.0, 1.0) == 0.0,
                  L"show cost: renderer tone map + composition per shown frame; PushMPC's tone map once; fullscreen SDR nothing");
            const Choice a = Decide(LadderMed(), dd, w240, {}, {});
            check(a.coreToneMap && a.multiplier == 10 && a.predictedMs <= a.budgetMs, L"HDR on an SDR desktop, windowed 240 Hz: PushMPC tone-maps, 10x fits",
                  std::format(L"{}x core {} {:.1f}/{:.1f} | {}", a.multiplier, int(a.coreToneMap), a.predictedMs, a.budgetMs, a.toneMapNote));
            Settings player; player.preset = AutoPreset::Smoothness; player.fgQuality = FgQuality::Medium; player.hdrToSdr = HdrToSdr::Player;
            const Choice b = Decide(player, dd, w240, {}, {}), bf = Decide(player, dd, vrr240, {}, {});
            check(!b.coreToneMap && b.multiplier == 5 && bf.multiplier == 10, L"HDR to SDR by the renderer: windowed 240 Hz 5x (10x would not fit), fullscreen VRR 10x",
                  std::format(L"{}x / {}x | {}", b.multiplier, bf.multiplier, b.stoppedAt));
            const Choice h = Decide(LadderMed(), dd, hdrOn, {}, {});
            check(!h.coreToneMap && h.toneMapNote.find(L"Windows HDR is on") != std::wstring::npos, L"Windows HDR on: no tone map (HDR10 to the renderer)", h.toneMapNote);
            Settings forced; forced.preset = AutoPreset::Smoothness; forced.fgQuality = FgQuality::Medium; forced.hdrToSdr = HdrToSdr::PushMpc; forced.smoother = kOff;
            check(Decide(forced, dd, w240, {}, {}).coreToneMap && !Decide(LadderMed(), { 1920, 1080, 23.976, false, 0.5 }, w240, {}, {}).coreToneMap,
                  L"HdrToSdr PushMPC is honoured (Smoother off too); an SDR source never tone-maps");
            // the fixed-refresh spare: a GPU 10 % slower than the 5090 tables
            Costs slower; slower.fgScale[kKeyVfgMed] = 1.1;
            const Source clipA{ 1920, 1040, 23.976, false, 0.5 };
            const Choice f = Decide(LadderMed(), clipA, w240, slower, {}), v = Decide(LadderMed(), clipA, vrr240, slower, {});
            check(EveryRefresh(w240, 239.76) && !EveryRefresh(w240, 119.88) && !EveryRefresh(vrr240, 239.76),
                  L"one new frame per refresh: 10x at 240 Hz fixed, not 5x, not with VRR");
            check(f.multiplier == 5 && f.stoppedAt.find(L"spare") != std::wstring::npos && v.multiplier == 10,
                  L"windowed 10x at the budget edge: 5x (even cadence, said so); fullscreen VRR keeps 10x", std::format(L"{}x / {}x | {}", f.multiplier, v.multiplier, f.stoppedAt));
        }
        {   // Anime upscalers (round 5 item 7): candidates for animation only, by source class and cost; RTX VSR stays first on RTX
            // until the verdict; on GPUs without RTX VSR the best fitting one is the anime default; R8F64 / AnimeSR on DVD only
            auto withAnime = [](Gpu g) { g.available |= 1u << kCapAnimeSr; g.reason[kCapAnimeSr].clear(); return g; };
            const Gpu rdna3 = withAnime(Family(kRdna3, L"AMD Radeon RX 7900 XTX")), rtx50 = withAnime(Family(kRtx50, L"NVIDIA GeForce RTX 5090"));
            const Gpu rdnaNo = Family(kRdna3, L"AMD Radeon RX 7900 XTX");   // anime models not installed
            Display d; d.refreshHz = 240; d.width = 3840; d.height = 2160;
            Source bd{ 1920, 1080, 23.976, false, 0.5 }; bd.heldShare = 0.4; bd.contentClass = 1; bd.contentConf = 0.9f;   // measured drawn
            Source dvd = bd; dvd.w = 720; dvd.h = 480;
            Source p720 = bd; p720.w = 1280; p720.h = 720;
            Source live = bd; live.heldShare = 0.01; live.contentClass = 3;
            Source uhd = bd; uhd.w = 3840; uhd.h = 2160;
            const Choice a = Decide({}, bd, d, {}, rdna3);
            check(a.srMethod == Upscaler::Anime && (a.animeModel == 3 || a.animeModel == 0), L"anime SR: 1080p animation on a GPU without RTX VSR: ArtCNN C (the best that fits)", a.animeSrNote);
            const Choice b = Decide({}, dvd, d, {}, rdna3);
            check(b.srMethod == Upscaler::Anime && b.animeModel == 6, L"anime SR: DVD animation: ArtCNN R8F64 (heavy, DVD-class only) when it fits", b.animeSrNote);
            Costs slow; slow.card = 4.0;   // a slower card: R8F64 no longer fits a DVD's frame share, a C model does
            const Choice b2 = Decide({}, dvd, d, slow, rdna3);
            check(b2.srMethod == Upscaler::Anime && b2.animeModel != 6 && b2.animeModel != 10, L"anime SR: a slow card falls back to a lighter model", b2.animeSrNote);
            const Choice c3 = Decide({}, live, d, {}, rdna3);
            check(c3.srMethod != Upscaler::Anime, L"anime SR: never for live action", c3.animeSrNote);
            const Choice e = Decide({}, uhd, d, {}, rdna3);
            check(e.srMethod != Upscaler::Anime, L"anime SR: not on a source at the output size (2x / 4x models only)");
            // P302, the user's decision (12-05 "anime above DVD size"): with RTX VSR / Intel VSR, Auto picks the anime upscaler
            // on drawn content above DVD size (taller than 576 lines); DVD size and below keep the driver's VSR first
            const Choice f = Decide({}, bd, d, {}, rtx50);
            check(f.srMethod == Upscaler::Anime && f.animeModel >= 0 && f.animeSrNote.find(L"above DVD size (1080 lines)") != std::wstring::npos,
                  L"anime SR (P302): 1080p drawn on RTX (driver VSR present): the anime upscaler, the reason named", f.animeSrNote);
            const Choice f7 = Decide({}, p720, d, {}, rtx50);
            check(f7.srMethod == Upscaler::Anime, L"anime SR (P302): 720p drawn on RTX: the anime upscaler (above DVD size)", f7.animeSrNote);
            const Choice fd = Decide({}, dvd, d, {}, rtx50);
            Source pal = dvd; pal.h = 576;
            const Choice fp = Decide({}, pal, d, {}, rtx50);
            check(fd.srMethod == Upscaler::Rtx && fd.animeSrNote.find(L"candidate") == 0 && fd.animeSrNote.find(L"DVD size and below") != std::wstring::npos && fp.srMethod == Upscaler::Rtx,
                  L"anime SR (P302): DVD size (480 / 576 lines) on RTX: the driver's VSR stays first; the candidate is named", fd.animeSrNote);
            {   // P676 (B1): the FG ladder's upscaler cap (Costs.ladderUpCap) as a Decide input; each row with a flipping arm
                auto capC = [](int k) { Costs c; c.ladderUpCap = k; return c; };
                const Choice l0 = Decide({}, live, d, {}, rtx50), l2 = Decide({}, live, d, capC(2), rtx50), l3 = Decide({}, live, d, capC(3), rtx50), l4 = Decide({}, live, d, capC(4), rtx50);
                auto sameFg = [&](const Choice& x) { return x.multiplier == l0.multiplier && x.fgMethod == l0.fgMethod && x.fgQuality == l0.fgQuality; };
                check(l0.srMethod == Upscaler::Rtx && l0.srLevel > 3 && l2.srLevel <= 3 && l3.srLevel <= 2 && l4.srLevel == 1 && sameFg(l2) && sameFg(l3) && sameFg(l4)
                      && l4.predictedMs < l0.predictedMs && l0.multiplier >= 2,
                      L"ladder upscaler cap (P676): codes 2 / 3 / 4 clamp Auto's RTX VSR level to 3 / 2 / 1 at the same multiplier, method and quality (arm: code 0 -> level 4)",
                      std::format(L"levels {} / {} / {} / {}; {}x q {} ms {:.2f} -> {:.2f}", l0.srLevel, l2.srLevel, l3.srLevel, l4.srLevel, l0.multiplier, l0.fgQuality, l0.predictedMs, l4.predictedMs));
                Settings sh4; sh4.sharper = 4;
                const Choice p4 = Decide(sh4, live, d, capC(4), rtx50);
                check(p4.srLevel == 4 && l4.srLevel == 1, L"ladder upscaler cap (P676): a pinned RTX VSR level ignores the cap (arm: Auto's level under code 4 -> 1)",
                      std::format(L"pinned level {} under code 4; Auto level {}", p4.srLevel, l4.srLevel));
                Settings pinAn; pinAn.upscaler = Upscaler::Anime;
                const Choice a1 = Decide({}, bd, d, capC(1), rtx50), pa1 = Decide(pinAn, bd, d, capC(1), rtx50);
                check(f.srMethod == Upscaler::Anime && a1.srMethod == Upscaler::Rtx && a1.animeModel < 0 && pa1.srMethod == Upscaler::Anime,
                      L"ladder upscaler cap (P676): code 1 turns Auto's anime upscaler off (RTX VSR instead); a pinned anime upscaler keeps it (arm: code 0 -> anime)",
                      std::format(L"code 0 {}, code 1 {}, pinned under code 1 {}", int(f.srMethod), int(a1.srMethod), int(pa1.srMethod)));
                // the availability Auto publishes: the next code above the taken one with a cheaper plan at the same multiplier
                // (P801: the base is Auto's plan under the taken code, as the filter's Decide under the word's ask; it was the
                // uncapped plan, which offered a same-plan code 5 at taken 4)
                auto next = [&](const Settings& st, int taken) {
                    const Choice b = Decide(st, live, d, capC(taken), rtx50);
                    Settings ts = st; ts.autoCap = b.multiplier;
                    return LadderUpCapNext(b, taken, [&](int k) { return Decide(ts, live, d, capC(k), rtx50); });
                };
                const int n0 = next({}, 0), n2 = next({}, 2), n4 = next({}, 4), np = next(sh4, 0);
                check(n0 == 2 && n2 == 3 && n4 == 0 && np == 0,
                      L"ladder upscaler cap (P676): the published code skips a same-plan code (anime off on live action), re-arms per taken code, ends at the last level; pinned -> 0 (arm: Auto -> 2)",
                      std::format(L"taken 0 -> {}, taken 2 -> {}, taken 4 -> {}, pinned level -> {}; drawn 1080p (info) -> {}", n0, n2, n4, np,
                                  [&] { const Choice b = Decide({}, bd, d, {}, rtx50); Settings ts; ts.autoCap = b.multiplier;
                                        return LadderUpCapNext(b, 0, [&](int k) { return Decide(ts, bd, d, capC(k), rtx50); }); }()));
                // P801 (C2): code 5 = Auto's deband off, the last per-frame-cost rung (low-bitrate 8-bit live action: Auto deband on)
                Source lb = live; lb.bppEq = 0.2;
                const Choice b4 = Decide({}, lb, d, capC(4), rtx50), b5 = Decide({}, lb, d, capC(5), rtx50), b0 = Decide({}, lb, d, {}, rtx50);
                check(!live.tenBit && !l4.deband && b0.deband && b4.deband && !b5.deband && b5.srLevel == 1 && b4.srLevel == 1 && b5.multiplier == b4.multiplier && b5.fgMethod == b4.fgMethod &&
                      b5.fgQuality == b4.fgQuality && b5.guardFlow == b4.guardFlow && b5.predictedMs < b4.predictedMs - 1e-6 && b5.debandNote.find(L"to keep the frame rate") != std::wstring::npos && b5.debandNote.find(L"code") == std::wstring::npos,
                      L"ladder upscaler cap (P801): code 5 turns Auto's deband off at level 1, the same multiplier, method, quality and guard, cheaper (arm: code 4 -> deband on)",
                      std::format(L"deband code 0/4/5 {}/{}/{}; levels {} / {}; {}x q {} guard {}/{}; ms {:.3f} -> {:.3f}; {}", b0.deband, b4.deband, b5.deband, b4.srLevel, b5.srLevel,
                                  b5.multiplier, b5.fgQuality, b4.guardFlow, b5.guardFlow, b4.predictedMs, b5.predictedMs, b5.debandNote));
                Settings pinDb; pinDb.deband = 1;
                const Choice pd5 = Decide(pinDb, lb, d, capC(5), rtx50);
                check(pd5.deband && !b5.deband, L"ladder upscaler cap (P801): a pinned deband ignores code 5 (arm: Auto's deband under code 5 -> off)",
                      std::format(L"pinned {}, Auto {}", pd5.deband, b5.deband));
                auto nextOn = [&](const Source& sr, int taken) {
                    const Choice b = Decide({}, sr, d, capC(taken), rtx50);   // the filter's base: Auto's plan under the taken code
                    Settings ts; ts.autoCap = b.multiplier;
                    return LadderUpCapNext(b, taken, [&](int k) { return Decide(ts, sr, d, capC(k), rtx50); });
                };
                const int lb4 = nextOn(lb, 4), lb5 = nextOn(lb, 5), bd4 = nextOn(bd, 4);
                check(lb4 == 5 && lb5 == 0 && bd4 == 5 && n4 == 0,
                      L"ladder upscaler cap (P801): the published code goes on to 5 where Auto debands (live low bitrate, drawn), ends after 5 (arm: live action at 0.5 bits per pixel, no deband -> taken 4 -> 0)",
                      std::format(L"low-bitrate live taken 4 -> {}, taken 5 -> {}; drawn taken 4 -> {}; no-deband live taken 4 -> {}", lb4, lb5, bd4, n4));
                // P809: on battery with the Light profile the deband is off anyway: code 5 is not offered (arm: OnBattery = Same -> 5)
                {
                    Display db = d; db.battery = true;
                    auto nextBat = [&](BatteryMode m) {
                        Settings bs; bs.onBattery = m;
                        Settings ts = bs; ts.autoCap = Decide(bs, lb, db, capC(4), rtx50).multiplier;
                        const Choice b = Decide(ts, lb, db, capC(4), rtx50);   // the base under the same cap (P820: Light re-costs the 2x plan; the uncapped base has its own row below)
                        return LadderUpCapNext(b, 4, [&](int k) { return Decide(ts, lb, db, capC(k), rtx50); });
                    };
                    const int light = nextBat(BatteryMode::Light), same = nextBat(BatteryMode::Same);
                    check(light == 0 && same == 5, L"ladder upscaler cap (P809): battery Light (deband off anyway) offers no code 5 after 4 (arm: OnBattery = Same -> 5)",
                          std::format(L"Light taken 4 -> {}, Same taken 4 -> {}", light, same));
                    // P820: Light re-costs predictedMs for the plan that runs (2x, level 2, no deband / NR / guard optical flow).
                    // Known answer: a plan Light leaves alone (live, no deband, 2x cap, code 4: level 1) costs Same's minus the guard's flow
                    {
                        Settings ls; ls.onBattery = BatteryMode::Light; ls.autoCap = 2;
                        Settings ss = ls; ss.onBattery = BatteryMode::Same;
                        const Choice cl = Decide(ls, live, db, capC(4), rtx50), cs = Decide(ss, live, db, capC(4), rtx50);
                        const Costs kc = capC(4);
                        const double want = cs.guardFlow ? kc.guardFlow * kc.card : 0.0;
                        check(cl.multiplier == 2 && cs.multiplier == 2 && cl.srLevel == 1 && cs.srLevel == 1 && !cl.deband && !cs.deband && cl.fgMethod == cs.fgMethod && cl.fgQuality == cs.fgQuality
                              && cs.guardFlow && std::abs((cs.predictedMs - cl.predictedMs) - want) < 1e-6,
                              L"battery Light (P820): predictedMs is the plan that runs: Same's 2x level-1 plan minus the guard's optical flow (arm: costed before the clamp -> no difference)",
                              std::format(L"Same {:.3f} ms (flow {}), Light {:.3f} ms, want a {:.3f} ms difference", cs.predictedMs, cs.guardFlow, cl.predictedMs, want));
                    }
                    // P820: the filter-shaped base (Decide under the resolved / hold cap, here none, not the running multiplier): under Light
                    // its cost is the 2x plan's, so codes that change nothing under Light (1-3: the level is clamped to 2 anyway) are skipped
                    {
                        Settings bs; bs.onBattery = BatteryMode::Light;
                        const Choice fb = Decide(bs, lb, db, {}, rtx50);
                        Settings ts = bs; ts.autoCap = fb.multiplier;
                        const Choice t0 = Decide(ts, lb, db, {}, rtx50);
                        const int nb = LadderUpCapNext(fb, 0, [&](int k) { return Decide(ts, lb, db, capC(k), rtx50); });
                        check(fb.multiplier == 2 && t0.multiplier == 2 && fb.fgMethod == t0.fgMethod && fb.fgQuality == t0.fgQuality && fb.srLevel == t0.srLevel
                              && std::abs(fb.predictedMs - t0.predictedMs) < 1e-6 && nb == 4,
                              L"ladder upscaler cap (P820): battery Light, the filter's uncapped base costs the 2x plan that runs: taken 0 -> 4 (arm: costed before the clamp -> 1)",
                              std::format(L"base {}x m{} q{} level {} {:.3f} ms ({}); 2x trial m{} q{} level {} {:.3f} ms; taken 0 -> {}", fb.multiplier, int(fb.fgMethod), fb.fgQuality, fb.srLevel,
                                          fb.predictedMs, fb.smootherNote, int(t0.fgMethod), t0.fgQuality, t0.srLevel, t0.predictedMs, nb));
                    }
                }
            }
            Settings pinRtx; pinRtx.upscaler = Upscaler::Rtx;
            Settings pinAnime; pinAnime.upscaler = Upscaler::Anime;
            check(Decide(pinRtx, bd, d, {}, rtx50).srMethod == Upscaler::Rtx && Decide(pinAnime, dvd, d, {}, rtx50).srMethod == Upscaler::Anime,
                  L"anime SR (P302): a pinned choice wins (RTX VSR pinned at 1080p, the anime upscaler pinned at DVD size)");
            {   // P324 (d): under an upscaler pin the note names the pin, not the DVD-size rule (1040 / 1080 lines are above it)
                const Choice pr = Decide(pinRtx, bd, d, {}, rtx50);
                check(pr.srMethod == Upscaler::Rtx && pr.animeSrNote.find(L"candidate") == 0 && pr.animeSrNote.find(L"Upscaler pinned to RTX VSR") != std::wstring::npos &&
                      pr.animeSrNote.find(L"DVD size") == std::wstring::npos, L"anime SR (P324): RTX VSR pinned at 1080p: the note names the pin as the reason", pr.animeSrNote);
                check(fd.animeSrNote.find(L"pinned") == std::wstring::npos, L"anime SR (P324): Auto at DVD size keeps the DVD-size reason", fd.animeSrNote);
            }
            {   // P324 (a): the learned anime cost comes from the graph's GPU stage time (p95), never the blocked CPU wall time
                const double x = AnimeSrLearnFromGpu(6.52, 246, 1920, 1040);
                check(std::abs(x - 6.52 / (1920.0 * 1040 / 1e6)) < 1e-9 && std::abs(AnimeSrCostMs(3, 1920, 1040, 3840, 2080, 1.0, x) - 6.52) < 1e-9,
                      L"anime SR (P324): learned from GPU p95 6.52 ms at 1920x1040 -> 6.52 ms planned (no transfer on top)", std::to_wstring(x));
                check(AnimeSrLearnFromGpu(6.52, 47, 1920, 1040) < 0 && AnimeSrLearnFromGpu(0, 246, 1920, 1040) < 0 && AnimeSrLearnFromGpu(6.52, 246, 0, 0) < 0,
                      L"anime SR (P324): fewer than 48 GPU samples, no time or no size: nothing learned");
                check(AnimeSrCostMs(3, 1920, 1040, 3840, 2080, 1.0, -1.0) > 6.0 && AnimeSrCostMs(3, 1920, 1040, 3840, 2080, 1.0, -1.0) < 7.0,
                      L"anime SR (P324): the prior is unchanged (C4F32 at 1920x1040: about 6.5 ms with the transfer)", std::to_wstring(AnimeSrCostMs(3, 1920, 1040, 3840, 2080, 1.0, -1.0)));
                Costs lc; lc.animeSrLearned[3] = 2.0;   // a learned 2.0 ms/Mpx is used as is: 2.0 x 2.0736 Mpx
                check(std::abs(AnimeSrCostMs(3, 1920, 1080, 3840, 2160, 1.0, lc.animeSrLearned[3]) - 2.0 * 1920 * 1080 / 1e6) < 1e-9, L"anime SR (P324): a learned value is the whole stage cost");
            }
            {   // P333 (runs r3-09 / r3-10): learned in one session, planned with in the next (the GPU p95 8.27 ms is slower
                // than the 6.5 ms prior: before, it stayed untrusted until 3 sessions agreed and the next session planned 6.5 ms)
                const std::wstring key = std::wstring(L"AnimeSr-") + AnimeSrModel(3).id;
                learned::Values v; learned::Reset(v, L"gpu");
                const uint32_t s1 = learned::BeginSession(v);
                Costs c1; learned::LoadCosts(v, s1, c1);
                const double x = AnimeSrLearnFromGpu(8.272, 275, 1920, 1040);
                learned::SaveSession(v, s1, { { key, x } }, c1);
                const uint32_t s2 = learned::BeginSession(v);
                Costs c2; learned::LoadCosts(v, s2, c2);
                const AnimeSrPick pk = PickAnimeSr(1920, 1040, 3840, 2080, 23.976, false, c2.card, c2.animeSrLearned, 3);
                double oldRule = 0;
                const bool oldTrusts = learned::Resolve(learned::Decode(learned::Get(v, key + L".h")), s2, AnimeSrModel(3).msPerMpx * c2.card, oldRule, false);
                check(c2.animeSrLearned[3] > 0 && std::abs(pk.ms - 8.272) < 0.01 && !learned::Get(v, key).empty() && !oldTrusts,
                      L"anime SR (P333): learned 8.27 ms in session 1 -> session 2 plans 8.27 ms (the old 3-session rule kept the 6.5 ms prior)",
                      std::format(L"session 2 plans {:.2f} ms, saved {}, old rule trusts: {}", pk.ms, learned::Get(v, key), oldTrusts ? L"yes" : L"no"));
                const uint32_t s3 = learned::BeginSession(v);
                Costs c3; learned::LoadCosts(v, s3, c3);
                learned::SaveSession(v, s3, { { key, AnimeSrLearnFromGpu(6.0, 275, 1920, 1040) } }, c3);
                const uint32_t s4 = learned::BeginSession(v);
                Costs c4; learned::LoadCosts(v, s4, c4);
                const double ms4 = AnimeSrCostMs(3, 1920, 1040, 3840, 2080, c4.card, c4.animeSrLearned[3]);
                check(std::abs(ms4 - 6.0) < 0.01, L"anime SR (P333): a faster later session lowers the learned anime cost at once (6.0 ms next)", std::format(L"{:.2f} ms", ms4));
                Costs c0; learned::Values e; learned::Reset(e, L"gpu"); learned::LoadCosts(e, learned::BeginSession(e), c0);
                check(c0.animeSrLearned[3] < 0, L"anime SR (P333): nothing measured -> the prior (no learned value)");
                // P333b (a): one session alone raises the anime cost to at most 1.5x its prior; 2 sessions that agree, uncapped
                const double prior = AnimeSrCostMs(3, 1920, 1040, 3840, 2080, 1.0, -1.0);
                learned::Values sv; learned::Reset(sv, L"gpu");
                auto sess = [&](learned::Values& vv, double measuredMs, const std::vector<std::wstring>& skip) {   // one session: load, measure (< 0: none), save
                    const uint32_t sid = learned::BeginSession(vv);
                    Costs cc; learned::LoadCosts(vv, sid, cc);
                    std::map<std::wstring, double> m;
                    if (measuredMs > 0) m[key] = AnimeSrLearnFromGpu(measuredMs, 275, 1920, 1040);
                    learned::SaveSession(vv, sid, m, cc, skip);
                };
                auto planNext = [&](learned::Values vv, Costs* out = nullptr) {   // what the next session loads and plans (a copy)
                    const uint32_t sid = learned::BeginSession(vv);
                    Costs cc; learned::LoadCosts(vv, sid, cc);
                    if (out) *out = cc;
                    return AnimeSrCostMs(3, 1920, 1040, 3840, 2080, cc.card, cc.animeSrLearned[3]);
                };
                sess(sv, 3.0 * prior, {});
                const double one = planNext(sv);
                sess(sv, 3.0 * prior, {});
                const double two = planNext(sv);
                check(one <= 1.5 * prior + 0.02 && one >= 1.5 * prior - 0.02 && std::abs(two - 3.0 * prior) < 0.02,
                      L"anime SR (P333b): a one-session spike to 3x the prior is capped at 1.5x (9.75 ms); two sessions that agree count it",
                      std::format(L"prior {:.2f}, after 1 session {:.2f}, after 2 {:.2f} ms", prior, one, two));
                // (b) the two agreeing 3x sessions make Auto skip C4F32 at 23.976 fps (19.5 ms of 14.6 allowed); each session that
                // skips it marks it, and its entries expire after 3 sessions, so C4F32 is planned (and measured) again
                auto pickOf = [&](const learned::Values& vv, int& skipped) {
                    Costs cc; planNext(vv, &cc);
                    const AnimeSrPick pk = PickAnimeSr(1920, 1040, 3840, 2080, 23.976, false, cc.card, cc.animeSrLearned, -1);
                    skipped = AnimeSrSkippedByLearned(pk, 1920, 1040, 3840, 2080, 23.976, false, cc.card, cc.animeSrLearned);
                    return pk.model;
                };
                learned::Values ctl = sv;
                int skipSessions = 0, skipNow = -1, back = -1;
                for (int k = 0; k < 10; ++k) {
                    const int m = pickOf(sv, skipNow);
                    if (m == 3) { back = k; break; }
                    if (skipNow != 3) break;
                    ++skipSessions;
                    sess(sv, -1, { key });
                }
                int ctlSkip = -1;
                for (int k = 0; k < 3; ++k) sess(ctl, -1, {});   // not marked: the 20-session staleness
                const int ctlModel = pickOf(ctl, ctlSkip);
                check(back >= 1 && skipSessions <= 3 && ctlModel != 3 && ctlSkip == 3,
                      L"anime SR (P333b): a learned value that makes Auto skip the model expires within 3 sessions (unmarked: still skipped)",
                      std::format(L"skipped {} session(s), planned again at session +{}; unmarked control picks model {}", skipSessions, back, ctlModel));
            }
            {   // P333 (run r3-07): Auto's step back from an upgrade that did not hold: in place only with no generated frames left
                check(!StepBackInPlace(1) && StepBackInPlace(2), L"Auto step back (P333): at the 2X midpoints through the seamless swap, with no generated frames in place");
            }
            {   // P324 (b): the cut guard's optical flow is reserved before the RTX VSR fill, with hysteresis for a running guard
                Settings sm; sm.preset = AutoPreset::Smoothness;
                int raisedNoFlow = 0, raisedWithFlow = 0, held = 0, overHold = 0, offDiffers = 0;
                for (double b4 = 0.0; b4 <= 30.0; b4 += 0.05) {
                    Costs cc; cc.base4k = b4;
                    const Choice r = Decide(sm, live, d, cc, rtx50);
                    Settings s1 = sm; s1.sharper = 1;   // the same plan at level 1: did the flow fit there?
                    const Choice r1 = Decide(s1, live, d, cc, rtx50);
                    if (r.multiplier >= 2 && r.sr && r.srLevel >= 2) { if (r.guardFlow) ++raisedWithFlow; else if (r1.guardFlow && r1.multiplier == r.multiplier) ++raisedNoFlow; }
                    for (const Settings& st : { sm, Settings{} }) {
                        Costs c1 = cc; c1.guardFlowRunning = 1;
                        Costs c0 = cc; c0.guardFlowRunning = 0;
                        const Choice n = Decide(st, live, d, cc, rtx50), h = Decide(st, live, d, c1, rtx50), o = Decide(st, live, d, c0, rtx50);
                        if (n.multiplier >= 2 && !n.guardFlow && h.guardFlow) ++held;
                        if (h.multiplier >= 2 && h.guardFlow && h.predictedMs > h.budgetMs + kGuardFlowHoldMs + 1e-9) ++overHold;
                        if (o.guardFlow != n.guardFlow || o.srLevel != n.srLevel || o.multiplier != n.multiplier) ++offDiffers;
                    }
                }
                check(raisedNoFlow == 0 && raisedWithFlow > 0, L"cut guard (P324): Prefer smoothness never raises RTX VSR into the optical flow's room",
                      std::format(L"raised with flow {}, raised without {}", raisedWithFlow, raisedNoFlow));
                check(held > 0 && overHold == 0, L"cut guard (P324): a running guard with optical flow keeps it up to 1 ms over (no 3 -> 1 at a swap)",
                      std::format(L"held {}, beyond the hold {}", held, overHold));
                check(offDiffers == 0, L"cut guard (P324): a running guard without optical flow decides as with no graph");
            }
            Costs heavy; heavy.card = 200.0;   // no anime model fits the frame time beside the rest: the driver's VSR instead
            const Choice fo = Decide({}, bd, d, heavy, rtx50);
            check(fo.srMethod == Upscaler::Rtx && fo.animeModel < 0 && fo.animeSrNote.find(L"none fits") == 0,
                  L"anime SR (P302): over the budget above DVD size: the driver's VSR (said so)", fo.animeSrNote);
            {   // the same rule for every driver Video Super Resolution (content_detect.h AutoAnimeSrBesideVsr): Intel VSR too
                Gpu ivsr = rdna3; ivsr.available |= 1u << kCapIvsr; ivsr.reason[kCapIvsr].clear();
                const Choice iv = Decide({}, bd, d, {}, ivsr), ivd = Decide({}, dvd, d, {}, ivsr);
                check(iv.srMethod == Upscaler::Anime && ivd.srMethod != Upscaler::Anime,
                      L"anime SR (P302): Intel VSR: the anime upscaler above DVD size, Intel VSR first at DVD size (the shared rule)", iv.animeSrNote + L" | " + ivd.animeSrNote);
                // an Intel GPU with XeSS SR but no Intel VSR: no driver VSR, so the anime model on drawn animation (as on AMD)
                Gpu xe = withAnime(Family(kIntel, L"Intel Arc A770")); xe.available |= 1u << kCapXessSr; xe.reason[kCapXessSr].clear();
                const Choice xa = Decide({}, bd, d, {}, xe), xl = Decide({}, live, d, {}, xe);
                check(xa.srMethod == Upscaler::Anime && xl.srMethod != Upscaler::Anime, L"anime SR: XeSS-only GPU: the anime model on drawn, XeSS / FSR on live action", xa.animeSrNote + L" | " + xl.sharperNote);
                Gpu xv = xe; xv.available |= 1u << kCapIvsr; xv.reason[kCapIvsr].clear();
                check(Decide({}, dvd, d, {}, xv).srMethod != Upscaler::Anime && Decide({}, bd, d, {}, xv).srMethod == Upscaler::Anime,
                      L"anime SR (P302): with Intel VSR too: the driver's VSR first at DVD size, the anime upscaler at 1080p");
                // HDR: pushcore feeds the model its SDR-like proxy (AnimeSrFeed::PushcoreProxy): allowed
                Source hdrBd = bd; hdrBd.hdr = true; hdrBd.tenBit = true;
                Display dh = d; dh.hdr = true;   // HDR in and out: the traced path (hdrWorking, the SDR-like proxy)
                const Choice hv = Decide({}, hdrBd, dh, {}, rdna3);
                check(hv.srMethod == Upscaler::Anime, L"anime SR: an HDR source in pushcore (SDR-like proxy, restored onto HDR) keeps the anime model", hv.animeSrNote);
            }
            Settings asked; asked.upscaler = Upscaler::Anime;
            Settings askedSr = asked; askedSr.animeModel = L"animesr-v2";
            const Choice g1 = Decide(asked, bd, d, {}, rtx50), g2 = Decide(askedSr, dvd, d, {}, rtx50);
            check(g1.srMethod == Upscaler::Anime && g1.animeModel >= 0 && g2.animeModel == 10, L"anime SR: Upscaler Anime on RTX: Auto's model, or the setting's (AnimeSR on DVD)", g2.animeSrNote);
            Settings askedR8 = asked; askedR8.animeModel = L"cunny-8x32";
            check(Decide(askedR8, bd, d, {}, rdna3).animeModel == 9, L"anime SR: the setting's CuNNy model is used");
            {   // G6 (P136): Upscaler Anime is a hard pin (pinned values win): it runs before the drawn verdict (contentClass 0,
                // Animation Auto: r.animation false) and on content measured as not drawn; Auto on the same input does not
                Source unknown = bd; unknown.contentClass = 0; unknown.contentConf = 0.0f;
                for (const Gpu* gp : { &rtx50, &rdna3 }) {
                    const Choice pin = Decide(asked, unknown, d, {}, *gp), au = Decide({}, unknown, d, {}, *gp);
                    check(!pin.animation && pin.srMethod == Upscaler::Anime && pin.animeModel >= 0 && pin.animeSrNote.find(L"pinned") == 0,
                          L"anime SR pin: runs before the verdict (contentClass 0), the note says pinned", pin.animeSrNote);
                    check(au.srMethod != Upscaler::Anime && au.animeModel < 0, L"anime SR: Auto still waits for the verdict on the same input", au.animeSrNote);
                    const Choice pinLive = Decide(asked, live, d, {}, *gp);
                    check(pinLive.srMethod == Upscaler::Anime && pinLive.animeModel >= 0, L"anime SR pin: also on content measured as live action", pinLive.animeSrNote);
                    const Choice pinDrawn = Decide(asked, bd, d, {}, *gp);
                    check(pinDrawn.srMethod == pin.srMethod && pinDrawn.animeModel == pin.animeModel, L"anime SR pin: the verdict does not change the upscaler (no rebuild at the verdict)",
                          std::to_wstring(pin.animeModel) + L" / " + std::to_wstring(pinDrawn.animeModel));
                }
                const Choice pinR8 = Decide(askedR8, unknown, d, {}, rdna3);
                check(pinR8.animeModel == 9, L"anime SR pin: the setting's model before the verdict", pinR8.animeSrNote);
                const Choice pinUhd = Decide(asked, uhd, d, {}, rtx50);
                check(pinUhd.srMethod != Upscaler::Anime && pinUhd.animeSrNote.find(L"pinned, not used") == 0, L"anime SR pin: capability gates stay (no enlargement at the output size)", pinUhd.animeSrNote);
                const Choice pinNo = Decide(asked, unknown, d, {}, rdnaNo);
                check(pinNo.srMethod == Upscaler::Fsr && pinNo.animeSrNote == L"pinned, not available", L"anime SR pin: without its files the GPU keeps FSR", pinNo.animeSrNote);
                // P142: a pin with no model inside the share (a 1080p drawn source at 120 fps: the transfer alone is over
                // the budget) runs the lightest model (CuNNy fast on the priors), the note says over budget; Auto on the
                // same input (measured drawn, RX 7900 XTX: Auto would take an anime model if one fitted) takes none
                Source fast = bd; fast.fps = 120.0;
                for (const Gpu* gp : { &rtx50, &rdna3 }) {
                    const Choice pinFast = Decide(asked, fast, d, {}, *gp);
                    check(pinFast.srMethod == Upscaler::Anime && pinFast.animeModel == 7 && pinFast.animeSrNote.find(L"pinned") == 0 &&
                          pinFast.animeSrNote.find(L"over budget") != std::wstring::npos, L"anime SR pin: no model fits the budget: the lightest one runs, over budget", pinFast.animeSrNote);
                }
                const Choice auFast = Decide({}, fast, d, {}, rdna3);
                check(auFast.srMethod != Upscaler::Anime && auFast.animeModel < 0 && auFast.animeSrNote.find(L"no anime upscaler fits") == 0,
                      L"anime SR: Auto with the same tiny budget takes no anime model", auFast.animeSrNote);
                // P145: the shared helper the Kodi / VLC / vsplugin pin paths call (card 1.0, no learned costs, as there)
                const auto hPin = pm::PickAnimeSrOrLightest(1920, 1080, 3840, 2160, 120.0, false, 1.0, nullptr, -1, true);
                const auto hLight = pm::LightestAnimeSr(1920, 1080, 3840, 2160, 120.0, false, 1.0, nullptr);
                check(hPin.model == 7 && hPin.model == hLight.model && hPin.note == hLight.note && hPin.note.find(L"over budget") != std::wstring::npos,
                      L"anime SR helper: pinned, nothing in budget: the lightest model, over budget", hPin.note);
                const auto hAuto = pm::PickAnimeSrOrLightest(1920, 1080, 3840, 2160, 120.0, false, 1.0, nullptr, -1, false);
                check(hAuto.model < 0 && hAuto.note.find(L"no anime upscaler fits") == 0, L"anime SR helper: Auto, nothing in budget: no model", hAuto.note);
                const auto hFits = pm::PickAnimeSrOrLightest(1920, 1080, 3840, 2160, 24.0, false, 1.0, nullptr, -1, true);
                const auto pFits = pm::PickAnimeSr(1920, 1080, 3840, 2160, 24.0, false, 1.0, nullptr, -1);
                check(hFits.model >= 0 && hFits.model == pFits.model && hFits.note == pFits.note, L"anime SR helper: pinned, a model fits: PickAnimeSr's pick", hFits.note);
            }
            const Choice h = Decide({}, bd, d, {}, rdnaNo);
            check(h.srMethod == Upscaler::Fsr, L"anime SR: without its files the GPU keeps FSR");
            Source lowRate = bd; lowRate.bppEq = 0.02;
            const Choice l = Decide({}, lowRate, d, {}, rdna3);
            check(l.animeModel == 0 || l.animeModel == 3, L"anime SR: a low-bitrate source keeps the plain model (_DS never automatic: measured worse)", l.animeSrNote);
            {   // drawn + rendered 3D CG (ContentDetect's cg flag): the plain anime model even at a low bitrate, hold repair on,
                // sign hold / line art / the anime deband preset off (DrawnPolicy kPolicyDrawnCg)
                Source cg = lowRate; cg.contentCg = true;
                const Choice q = Decide({}, cg, d, {}, rdna3);
                check(q.srMethod == Upscaler::Anime && (q.animeModel == 0 || q.animeModel == 3), L"drawn CG: the plain anime model at a low bitrate (never _DS)", q.animeSrNote);
                check(q.animation && q.drawnCg && (q.holdFlags & 6u) == 0, L"drawn CG: held drawings re-timed, no line art, no sign hold", q.animNote);
                Source cg8 = cg; cg8.bppEq = 0.3; cg8.tenBit = false; cg8.hdr = false;
                Source hd8 = cg8; hd8.contentCg = false;
                const Choice r1 = Decide({}, cg8, d, {}, rdna3), r2 = Decide({}, hd8, d, {}, rdna3);
                check(r1.debandStrength != 3 && r2.debandStrength == 3, L"drawn CG: the normal deband rule, hand-drawn the anime preset", r1.debandNote + L" | " + r2.debandNote);
                check((r2.holdFlags & 6u) == 4u && !r2.drawnCg, L"hand-drawn: sign hold on, line art off in Auto (P27)", r2.animNote);
                check(!(r2.holdFlags & 32u), L"hand-drawn: the sign hold's first text gate (not the strict one)", std::to_wstring(r2.holdFlags));
                Source liveCg = live; liveCg.contentCg = true;   // a stale flag on non-drawn content changes nothing
                const Choice r3 = Decide({}, liveCg, d, {}, rdna3);
                check(!r3.animation && r3.srMethod != Upscaler::Anime && (r3.holdFlags & 6u) == 0, L"not drawn: no drawn treatment whatever the CG flag");
                Settings animOn; animOn.animation = 1;   // the user's Animation On over live action: the sign hold runs with the strict gate
                const Choice r4 = Decide(animOn, live, d, {}, rdna3);
                check((r4.holdFlags & 4u) && (r4.holdFlags & 32u), L"Animation On over live action: the sign hold's strict text gate (measured class)", std::to_wstring(r4.holdFlags));
            }
            Costs learned; learned.animeSrLearned[3] = 40.0; learned.animeSrLearned[0] = 40.0;   // measured slow on this card
            const Choice m = Decide(Ladder(), bd, d, learned, rdna3);
            check(m.animeModel != 3 && m.animeModel != 0, L"anime SR: this card's measurement replaces the prior", m.animeSrNote);
            const Choice n = Decide(Ladder(), p720, d, {}, rdna3);
            check(n.animeModel != 6 && n.animeModel != 10, L"anime SR: 720p never gets the DVD-only models", n.animeSrNote);
            check(AnimeSrModelIndex(L"ARTCNN-C4F32") == 3 && AnimeSrModelIndex(L"apisr") == -1 && AnimeSrModel(10).scale == 4, L"anime SR: model table");
            check(!Decide(Ladder(), bd, d, {}, rdna3).sameGraph(Decide(Ladder(), dvd, d, {}, rdna3)), L"anime SR: another model is another graph");
        }
        check(!CoreOutputStalled(800, 40, true) && !CoreOutputStalled(5000, 10, true) && !CoreOutputStalled(5000, 40, false) && CoreOutputStalled(1600, 24, true),
              L"no-output guard: source frames shown after 1.5 s and 24 frames in, nothing out (playing)");
        {   // the delivery check: late frames at 10x cap Auto one step lower; at 240 Hz fixed that is 5x (the even cadence), VRR 9x
            check(!DeliveryOverloaded(9, 100) && !DeliveryOverloaded(20, 4000) && DeliveryOverloaded(30, 2400), L"delivery check: 1 % late (and at least 10 frames) in 10 s");
            Settings capped; capped.preset = AutoPreset::Smoothness; capped.autoCap = 9;
            const Source clipA{ 1920, 1040, 23.976, false, 0.5 };
            const Choice w = Decide(capped, clipA, d4k, {}, {}), v = Decide(capped, clipA, d4kVrr, {}, {});
            check(w.multiplier == 5 && v.multiplier == 9 && v.stoppedAt.find(L"delivery measured") != std::wstring::npos,
                  L"delivery check: capped at 9x -> 5x windowed (even), 9x VRR (said so)", std::format(L"{}x / {}x: {}", w.multiplier, v.multiplier, v.stoppedAt));
            DeliveryCap dc;
            const bool c1 = dc.Update(true, 10, 10000) && dc.cap == 9;
            int opened = 0; for (int i = 0; i < 6; ++i) opened += dc.Update(false, 9, 10000) ? 1 : 0;   // 60 s clean
            const bool c2 = opened == 1 && dc.cap == 10;
            const bool c3 = dc.Update(true, 10, 10000) && dc.cap == 9;                                  // 10x fails again
            int n = 0; while (!dc.Update(false, 9, 10000) && n < 100) ++n;                              // now 120 s
            const bool c4 = n == 11 && dc.cap == 10;
            const bool c5 = DeliveryCap{}.Update(true, 2, 10000) == false;                              // nothing below 2x
            check(c1 && c2 && c3 && c4 && c5, L"delivery check: one step down, back up after 60 s clean, 120 s after a second failure",
                  std::format(L"{} {} {} {} {} (n {})", c1, c2, c3, c4, c5, n));
            // P461: only a tightening cap keeps the running quality / VSR level for its step (none -> 7, 7 -> 3); same, opened, or none: no
            const bool k = CapJustTightened(7, 0) && CapJustTightened(3, 7) && !CapJustTightened(7, 7) && !CapJustTightened(8, 7) && !CapJustTightened(0, 7) && !CapJustTightened(0, 0);
            check(k, L"P461 cap step keeps quality: only when the cap tightens (none -> 7, 7 -> 3)");
            // P464: why the cap step must keep the upscaler: Prefer smoothness keeps RTX VSR when the anime upscaler costs a step
            // (8x vs 6x), but once a cap evens the two (4x and 4x) it takes the anime upscaler: a rebuild at the cap without the keep
            Choice wa; wa.multiplier = 6; wa.srMethod = Upscaler::Anime; Choice wv; wv.multiplier = 8; wv.srMethod = Upscaler::Rtx;
            Choice ca = wa, cv = wv; ca.multiplier = 4; cv.multiplier = 4;
            const bool flips = AnimeSrOrFgStep(AutoPreset::Smoothness, wa, wv).srMethod == Upscaler::Rtx && AnimeSrOrFgStep(AutoPreset::Smoothness, ca, cv).srMethod == Upscaler::Anime;
            struct P { uint32_t sr = 1, srMethod = 0, animeSrModel = 0, srFamily = 1, srQuality = 4, cutGuard = 1, holdFlags = 72; };
            P cur, want; want.srMethod = 6; want.animeSrModel = 2; want.srFamily = 0; want.srQuality = 2; want.cutGuard = 3; want.holdFlags = 78;
            P next = want; const unsigned kept = CapStepKeepRunning(cur, next);
            const bool keeps = kept == 7u && next.srMethod == 0 && next.animeSrModel == 0 && next.srFamily == 1 && next.srQuality == 4 && next.cutGuard == 1 && next.holdFlags == 72;
            P same = cur; const bool none = CapStepKeepRunning(cur, same) == 0u;
            P off = want; off.sr = 0; P curOff = cur; curOff.sr = 0; const unsigned keptOff = CapStepKeepRunning(curOff, off);   // no upscaler: only guard + holds
            // the hold while the cap stays: a switch to the anime upscaler is held, a switch away from it (lighter) is not
            P n2 = want; const bool held = CapHoldUpscaler(cur, n2, 6u) && n2.srMethod == 0;
            P animeCur = want, toRtx = cur; const bool free = !CapHoldUpscaler(animeCur, toRtx, 6u) && toRtx.srMethod == 0;
            P sameAnime = want; const bool sameFree = !CapHoldUpscaler(animeCur, sameAnime, 6u);
            check(flips && keeps && none && keptOff == 6u && held && free && sameFree,
                  L"P464 cap step keeps the running upscaler, cut guard and holds (Prefer smoothness flips to the anime upscaler at an even cap)",
                  std::format(L"flips {} kept {} none {} off {} held {} free {} same {}", flips, kept, none, keptOff, held, free, sameFree));
        }
        {   // P460: the delivery check needs the screen to confirm (P455 threshold) when the renderer's counters are there;
            // the r11-04 case: 26 of 2171 late at 8x 29.97 / 240 Hz, 40 windows of 60 expected frames, the screen full
            auto run10s = [](const std::vector<int>& miss) {   // missing frames per 250-ms window (60 expected each)
                CapScreen cs;
                for (int i = 0; i < 40; ++i) {
                    ScrWin w; w.qpOk = true; w.expected = 60; const int m = i < int(miss.size()) ? miss[size_t(i)] : 0;
                    w.drawn = uint32_t(60 - m); w.rdrop = 0; cs.Push(w);
                }
                return cs;
            };
            const bool lateNow = DeliveryOverloaded(26, 2171);
            std::vector<int> full(40, 0); full[5] = full[17] = full[30] = 1;   // r11-04: 3 windows 1 frame short
            const CapScreen sFull = run10s(full);
            const bool a = lateNow && !DeliveryCapConfirmed(lateNow, sFull.valid, sFull.confirmed);
            std::vector<int> burst(40, 0); burst[10] = 8; burst[11] = 8; burst[12] = 7; burst[13] = 7;   // 30 missing, 4 windows in a row > 10 %
            const CapScreen sBurst = run10s(burst);
            const bool capB = DeliveryCapConfirmed(lateNow, sBurst.valid, sBurst.confirmed);
            DeliveryCap dc; const bool upd = dc.Update(capB, 8, 10000);
            Settings capped; capped.preset = AutoPreset::Smoothness; capped.autoCap = dc.cap;
            const Choice c = Decide(capped, { 1920, 1080, 29.97, false, 0.5 }, d4k, {}, {});
            const bool b = capB && upd && dc.cap == 7 && c.multiplier == 4 && sBurst.missing == 30;
            std::vector<int> spread(40, 0); for (int i = 0; i < 30; ++i) spread[size_t(i)] = 1;   // the same 30 missing, 1 per window
            const CapScreen sSpread = run10s(spread);
            const bool sp = !DeliveryCapConfirmed(lateNow, sSpread.valid, sSpread.confirmed);
            CapScreen none;   // no IQualProp (or fallen back): nothing pushed -> today's rule
            const bool n0 = DeliveryCapConfirmed(lateNow, none.valid, none.confirmed) && !DeliveryCapConfirmed(DeliveryOverloaded(9, 2171), none.valid, none.confirmed);
            ScrWin tr; tr.qpOk = true; tr.expected = 60; tr.drawn = 40; tr.transition = true; CapScreen sTr; for (int i = 0; i < 40; ++i) sTr.Push(tr);
            const bool t0 = sTr.valid == 0 && DeliveryCapConfirmed(lateNow, sTr.valid, sTr.confirmed);   // only transitions: no evidence
            check(a && b && sp && n0 && t0, L"P460 delivery check + screen: 26 of 2171 late, screen full -> no cap; + 30 missing in 4 windows -> cap 7 -> 4x at 29.97 / 240 Hz; 30 spread -> no cap; no counters -> cap as before",
                  std::format(L"full {} (valid {} conf {}); burst {} (conf {} cap {} -> {}x, missing {}); spread {} (conf {}); none {}; transitions {}",
                              a, sFull.valid, sFull.confirmed, b, sBurst.confirmed, dc.cap, c.multiplier, sBurst.missing, sp, sSpread.confirmed, n0, t0));
        }
        {   // bits per pixel at 1080p quality; Neural Rendering (CleanUp) only when the user turns it on, never by Auto
            const DWORD hvc1 = DWORD('H' | ('V' << 8) | ('C' << 16) | ('1' << 24)), h264 = DWORD('H' | ('2' << 8) | ('6' << 16) | ('4' << 24));
            const double web4k = BitsPerPixel(16.55e6, 3840, 2160, 24.0, hvc1), web1080 = BitsPerPixel(6e6, 1920, 1080, 23.976, h264), uhdbd = BitsPerPixel(60e6, 3840, 2160, 23.976, hvc1);
            check(web4k > kLowBitrateBpp && web1080 <= kLowBitrateBpp && uhdbd >= kHighBitrateBpp,
                  L"bits per pixel at 1080p quality: 4K HEVC 16.5 Mbit/s not low, 1080p H.264 6 Mbit/s low, UHD Blu-ray high",
                  std::format(L"{:.3f} / {:.3f} / {:.3f}", web4k, web1080, uhdbd));
            {   // RTX VSR in Auto: on when the picture is enlarged; the high bitrate style at every bitrate where its files
                // are there (never the streaming style), else the standard style; no artifact reduction at the output size
                const Source webLow{ 1920, 1080, 23.976, false, 0.10, false }, bd{ 1920, 1080, 23.976, false, 0.5, false }, uhdLow{ 3840, 2160, 23.976, false, 0.10, false };
                Gpu noFam = Family(kRtx50, L"RTX 5090 (no VFX files)"); noFam.available &= ~(1u << kCapVsrFamilies);
                const Choice a = Decide({}, webLow, d4k, {}, {}), b = Decide({}, bd, d4k, {}, {}), n = Decide({}, webLow, d4k, {}, noFam), o = Decide({}, uhdLow, d4k, {}, {});
                check(a.sr && b.sr && n.sr && a.srFamily == int(VsrStyle::HighBitrate) && b.srFamily == int(VsrStyle::HighBitrate) && n.srFamily == int(VsrStyle::Standard) && !o.sr && !o.artifactReduction,
                      L"RTX VSR Auto: on at 2x, high bitrate style at 0.10 and 0.5 bits per pixel, standard without the VFX files, never streaming; no artifact reduction at 4K",
                      std::format(L"sr {}{}{}{} style {} {} {} ar {}", a.sr, b.sr, n.sr, o.sr, a.srFamily, b.srFamily, n.srFamily, o.artifactReduction));
            }
            {   // the Auto presets (the user's two, 2026-12-03: "Yes, two presets"): what Auto spends the GPU on first. Default
                // Prefer visuals; the former Balanced reads as Visuals, Performance (the old name of Smoothness) as Smoothness
                check(Settings{}.preset == AutoPreset::Visuals && ParseAutoPreset(L"visuals", AutoPreset::Smoothness) == AutoPreset::Visuals &&
                      ParseAutoPreset(L"Balanced", AutoPreset::Smoothness) == AutoPreset::Visuals && ParseAutoPreset(L"balanced", AutoPreset::Smoothness) == AutoPreset::Visuals &&
                      ParseAutoPreset(L"Smoothness", AutoPreset::Visuals) == AutoPreset::Smoothness && ParseAutoPreset(L"Performance", AutoPreset::Visuals) == AutoPreset::Smoothness &&
                      ParseAutoPreset(L"PreferPerformance", AutoPreset::Visuals) == AutoPreset::Smoothness && ParseAutoPreset(L"", AutoPreset::Visuals) == AutoPreset::Visuals &&
                      ParseAutoPreset(L"nonsense", AutoPreset::Smoothness) == AutoPreset::Smoothness &&
                      std::wstring(AutoPresetStr(AutoPreset::Visuals)) == L"Visuals" && std::wstring(AutoPresetStr(AutoPreset::Smoothness)) == L"Smoothness" &&
                      std::wstring(AutoPresetLabel(AutoPreset::Smoothness)) == L"Prefer smoothness",
                      L"Auto preset setting: default Visuals; Balanced reads as Visuals, Smoothness / Performance / PreferPerformance as Smoothness; unknown words keep the setting");
                Settings vis, perf; vis.preset = AutoPreset::Visuals; perf.preset = AutoPreset::Smoothness;
                const Display dV = d4kVrr;
                bool ok = true; std::wstring got;
                for (const double fps : { 23.976, 29.97, 59.94 }) {
                    const Source s1080{ 1920, 1080, fps, false, 0.5, false };
                    for (const Display& dd : { d4k, dV }) {
                        const Choice v = Decide(vis, s1080, dd, {}, {}), p = Decide(perf, s1080, dd, {}, {});
                        wprintf(L"  preset picks 1080p%.3f -> %ls: visuals %ls q%d %dx VSR L%d | smoothness %ls q%d %dx VSR L%d\n", fps, dd.name.c_str(),
                                FgMethodLabel(v.fgMethod), v.fgQuality, v.multiplier, v.srLevel, FgMethodLabel(p.fgMethod), p.fgQuality, p.multiplier, p.srLevel);
                        // Visuals: VFG at High (the user: "Prefer Visuals goes for VFG at high"), RTX VSR level 4 where VFG High
                        // reaches 2x next to it (24p / 30p), lower only as far as VFG High 2x needs (60p); Smoothness never
                        // fewer frames
                        const bool vOk = v.sr && v.fgMethod == FgMethod::Vfg && v.fgQuality == 2 && v.multiplier >= 2 && (fps > 50 || v.srLevel == 4) && v.srLevel >= 1 && v.multiplier <= p.multiplier;
                        Settings v1 = vis; v1.sharper = v.srLevel + 1;   // one VSR level more would not leave VFG High 2x
                        const bool vMin = v.srLevel == 4 || Decide(v1, s1080, dd, {}, {}).multiplier < 2 || Decide(v1, s1080, dd, {}, {}).fgQuality != 2;
                        if (!(vOk && vMin)) {
                            ok = false; got += std::format(L"[{:.2f} {}: v L{} q{} {}x p {}x] ", fps, dd.name, v.srLevel, v.fgQuality, v.multiplier, p.multiplier);
                        }
                    }
                }
                check(ok, L"Auto presets: visuals = VSR level 4, VFG only at High (VSR lower only as far as VFG High 2x needs); smoothness never fewer frames", got);
                {   // P15: the VSR fill counts the cut guard's cost in every preset, so no plan overruns its budget
                    bool fitOk = true; std::wstring fitGot;
                    for (const double fps : { 23.976, 29.97, 59.94 }) for (const Display& dd : { d4k, dV }) {
                        const Source s1080{ 1920, 1080, fps, false, 0.5, false };
                        for (const Settings* st : { &vis, &perf }) {
                            const Choice c = Decide(*st, s1080, dd, {}, {});
                            if (c.predictedMs > c.budgetMs) { fitOk = false; fitGot += std::format(L"[{:.2f} {} preset {}: {:.2f} of {:.2f} ms] ", fps, dd.name, (int)st->preset, c.predictedMs, c.budgetMs); }
                        }
                    }
                    check(fitOk, L"Auto presets: no plan's predicted time exceeds its budget (24/30/60p, both presets, 240 Hz fixed and VRR)", fitGot);
                    // P26: a pinned multiplier stays; Auto's quality (and VSR level) must make it fit, unless even VFG Low at VSR level 1 cannot
                    bool pinOk = true; std::wstring pinGot; int pinCases = 0, pinNoFit = 0;
                    for (const double fps : { 23.976, 29.97, 59.94 }) for (const Display& dd : { d4k, dV }) {
                        const Source s1080{ 1920, 1080, fps, false, 0.5, false };
                        for (const Settings* st : { &vis, &perf }) for (const int mx : { 2, 3, 4, 6, 8, 10 }) {
                            Settings pin = *st; pin.smoother = mx;
                            const Choice c = Decide(pin, s1080, dd, {}, {});
                            ++pinCases;
                            Settings floorS = pin; floorS.fgQuality = FgQuality::Low; floorS.sharper = 1;
                            const Choice lo = Decide(floorS, s1080, dd, {}, {});
                            const bool cannot = lo.predictedMs > lo.budgetMs;
                            if (cannot) ++pinNoFit;
                            if (c.predictedMs > c.budgetMs && !cannot) { pinOk = false; pinGot += std::format(L"[{:.2f} {} preset {} {}x: {:.2f} of {:.2f} ms] ", fps, dd.name, (int)st->preset, mx, c.predictedMs, c.budgetMs); }
                        }
                    }
                    wprintf(L"  pinned multipliers: %d cases, %d cannot fit even at Low, VSR level 1\n", pinCases, pinNoFit);
                    check(pinOk, L"Auto presets: a pinned multiplier (2..10x) fits its budget with Auto quality, unless even Low at VSR level 1 cannot", pinGot);
                }
                const Gpu g3060 = Family(kRtx30, L"RTX 3060");
                Costs slow; slow.card = 3.0;
                const Choice vw = Decide(vis, Source{ 1920, 1080, 59.94, false, 0.5, false }, d4k, slow, g3060);
                wprintf(L"  weak card 60p: visuals %ls q%d %dx VSR L%d, predicted %.2f of %.2f ms\n", FgMethodLabel(vw.fgMethod), vw.fgQuality, vw.multiplier, vw.srLevel, vw.predictedMs, vw.budgetMs);
                // Prefer visuals on this weak card, as properties over card factors 1.0..4.0, each against plans with RTX VSR's
                // level, VFG and its quality pinned (the user, 2026-12-02: "Fall back to Medium", "Yes, step down", "Yes,
                // allow Low"): (a) some level lets VFG High reach 2x: High 2x at the highest such level; (b) else some level
                // lets VFG Medium reach 2x: Medium at the highest such level; (c) else some level lets VFG Low reach 2x: Low at
                // the highest such level; (d) else no VFG 2x and a plan that fits the budget. At least one factor must take
                // (c); no plan may overrun the budget. The final level may sit above the highest such level: the budget fill
                // after frame generation raises RTX VSR without the fixed-refresh spare (kFixedRefreshSpareMs) that frame
                // generation's own fit needs, the same in every preset
                const Source s60{ 1920, 1080, 59.94, false, 0.5, false };
                auto vfg2 = [](const Choice& c, int q) { return c.fgMethod == FgMethod::Vfg && c.fgQuality == q && c.multiplier >= 2; };
                int nA = 0, nB = 0, nC = 0, nD = 0, nOver = 0, nOldOver = 0; bool scanOk = true; std::wstring scanGot;
                for (int ci = 10; ci <= 40; ++ci) {
                    Costs cs; cs.card = ci / 10.0;
                    const Choice a = Decide(vis, s60, d4k, cs, g3060);
                    auto pinned = [&](int lvl, FgQuality q) { Settings p = vis; p.sharper = lvl; p.fgMethod = FgMethod::Vfg; p.fgQuality = q; return Decide(p, s60, d4k, cs, g3060); };
                    // the highest level where the pinned quality reaches 2x, and its multiplier there: High, else Medium, else Low
                    int lv[3] = {}, mv[3] = {};
                    for (int qi = 2; qi >= 0 && !(qi < 2 && lv[qi + 1]); --qi)
                        for (int l = 4; l >= 1 && !lv[qi]; --l) { const Choice c = pinned(l, FgQuality(qi)); if (vfg2(c, qi)) { lv[qi] = l; mv[qi] = c.multiplier; } }
                    const bool fits = a.predictedMs <= a.budgetMs;
                    nOver += !fits;
                    bool ok1;
                    if (lv[2]) { ++nA; ok1 = vfg2(a, 2) && a.multiplier == mv[2] && a.srLevel >= lv[2]; }
                    else if (lv[1]) { ++nB; ok1 = vfg2(a, 1) && a.multiplier == mv[1] && a.srLevel >= lv[1]; }
                    else if (lv[0]) { ++nC; ok1 = vfg2(a, 0) && a.multiplier == mv[0] && a.srLevel >= lv[0]; }
                    else {
                        ++nD; ok1 = !(a.fgMethod == FgMethod::Vfg && a.multiplier >= 2) && fits && !a.stoppedAt.empty();
                        // the plan before P13: no frame generation at RTX VSR level 4
                        Settings old = vis; old.sharper = 4; old.smoother = kOff;
                        const Choice o = Decide(old, s60, d4k, cs, g3060);
                        if (o.predictedMs > o.budgetMs) ++nOldOver;
                    }
                    if (!ok1 || !fits) { scanOk = false; scanGot += std::format(L"[card {:.1f}: {} q{} {}x L{} {:.2f}/{:.2f} ms; pinned High L{} {}x, Medium L{} {}x, Low L{} {}x] ", cs.card, FgMethodLabel(a.fgMethod), a.fgQuality, a.multiplier, a.srLevel,
                                                                 a.predictedMs, a.budgetMs, lv[2], mv[2], lv[1], mv[1], lv[0], mv[0]); }
                }
                wprintf(L"  weak card scan 1.0..4.0: %d VFG High, %d VFG Medium, %d VFG Low, %d no VFG 2x (%d of them over budget at level 4 alone, the plan before P13); %d over budget\n", nA, nB, nC, nD, nOldOver, nOver);
                wprintf(L"  weak card 60p visuals stopped at: %ls\n", vw.stoppedAt.c_str());
                check(scanOk && nC > 0 && nOver == 0,
                      L"weak card: visuals: VFG High, else Medium, else Low 2x at the highest level, else no VFG; within budget",
                      std::format(L"weak v {} q{} {}x L{} {} | scan: {} High {} Medium {} Low {} none {} over {}", FgMethodLabel(vw.fgMethod), vw.fgQuality,
                                  vw.multiplier, vw.srLevel, vw.stoppedAt, nA, nB, nC, nD, nOver, scanGot));
                // what gives way when the plan does not hold, per preset. (1) frames late although the GPU timings fit (the
                // delivery check's cap): the multiplier comes down in every preset, Prefer visuals keeps VFG High under it.
                // (2) the GPU slower than its table (learned costs 40 % up): each preset re-plans in its own order
                const Source s24{ 1920, 1080, 23.976, false, 0.5, false };
                Settings vc = vis, pc = perf; vc.autoCap = 3; pc.autoCap = 3;
                const Choice vcap = Decide(vc, s24, dV, {}, {}), pcap = Decide(pc, s24, dV, {}, {});
                Costs slow40; slow40.fgScale[kKeyVfgLow] = slow40.fgScale[kKeyVfgMed] = slow40.fgScale[kKeyVfgHigh] = 1.4;
                const Choice v0 = Decide(vis, s24, dV, {}, {}), vs = Decide(vis, s24, dV, slow40, {}), p0 = Decide(perf, s24, dV, {}, {}), ps = Decide(perf, s24, dV, slow40, {});
                wprintf(L"  step-down 24p VRR: cap 3x: visuals q%d %dx, smoothness q%d %dx | GPU 40%% slower: visuals q%d %dx -> q%d %dx L%d, smoothness q%d %dx -> q%d %dx L%d\n",
                        vcap.fgQuality, vcap.multiplier, pcap.fgQuality, pcap.multiplier, v0.fgQuality, v0.multiplier, vs.fgQuality, vs.multiplier, vs.srLevel, p0.fgQuality, p0.multiplier, ps.fgQuality, ps.multiplier, ps.srLevel);
                check(vcap.multiplier <= 3 && vcap.fgQuality == 2 && pcap.multiplier <= 3 && vs.fgQuality == 2 && vs.fgMethod == FgMethod::Vfg && vs.multiplier <= v0.multiplier && vs.srLevel == 4
                      && ps.multiplier >= vs.multiplier && (ps.multiplier == p0.multiplier || ps.fgQuality == 0),
                      L"step-down per preset: late delivery caps the multiplier (visuals keeps High); a slower GPU: visuals keeps VSR 4 + High, smoothness gives quality before the multiplier",
                      std::format(L"cap v q{} {}x p {}x | slow v q{} {}x L{} p q{} {}x", vcap.fgQuality, vcap.multiplier, pcap.multiplier, vs.fgQuality, vs.multiplier, vs.srLevel, ps.fgQuality, ps.multiplier));
            }
            // the setting: Off by default; a legacy Auto (registry CleanUp, cleanup=auto) reads as Off; On / Off as before
            check(Settings{}.cleanUp == kOff && ParseNeuralRendering(L"Auto", kOff) == kOff && ParseNeuralRendering(L"auto", 1) == kOff &&
                  ParseNeuralRendering(L"On", kOff) == 1 && ParseNeuralRendering(L"1", kOff) == 1 && ParseNeuralRendering(L"Off", 1) == kOff &&
                  ParseNeuralRendering(L"", kOff) == kOff && ParseNeuralRendering(L"nonsense", 1) == 1,
                  L"Neural Rendering setting: default Off, a legacy Auto is Off, On / Off / unknown words as before");
            // (a) the default never turns it on, even where the old Auto rule fired (low bitrate, an NR runtime, budget to spare)
            const Source low1080{ 1920, 1080, 23.976, false, 0.10, false };
            Settings on; on.cleanUp = 1;
            Settings legacy; legacy.cleanUp = kAuto;
            const Choice cd = Decide({}, low1080, d60, {}, {});
            const Choice cl = Decide(legacy, low1080, d60, {}, {});
            const Choice co = Decide(on, low1080, d60, {}, {});
            check(!cd.nr && cd.cleanNote == L"off", L"Neural Rendering: the default never turns it on (low-bitrate 1080p, RTX 50, 60 Hz)",
                  std::format(L"nr {} ({})", int(cd.nr), cd.cleanNote));
            // (b) a legacy Auto that reached Decide unparsed is Off too, on the same inputs
            check(!cl.nr && cl.cleanNote == L"off", L"Neural Rendering: a legacy Auto never turns it on, even at 0.10 bits per pixel with time to spare",
                  std::format(L"nr {} ({})", int(cl.nr), cl.cleanNote));
            // (c) On turns it on there, and the plan with it fits at the same multiplier (where the old Auto turned it on)
            check(co.nr && co.cleanNote == L"on" && co.multiplier == cd.multiplier && co.predictedMs <= co.budgetMs,
                  L"Neural Rendering On: on, at the same multiplier, inside the budget",
                  std::format(L"nr {} ({}), {}x / {}x, {:.1f} of {:.1f} ms", int(co.nr), co.cleanNote, co.multiplier, cd.multiplier, co.predictedMs, co.budgetMs));
            // On is the user's choice: no budget gate (as before), so the plan with Smoother 12x at 4K keeps it on
            Settings f10; f10.smoother = 12;
            const Source low4k{ 3840, 2160, 24.0, true, 0.10, true };
            Settings f10on = f10; f10on.cleanUp = 1;
            const Choice ch = Decide(f10, low4k, d4k, {}, {});
            const Choice chOn = Decide(f10on, low4k, d4k, {}, {});
            check(!ch.nr && chOn.nr && chOn.cleanNote == L"on", L"Neural Rendering: off by default with Smoother 12x at 4K; On keeps it on there",
                  std::format(L"default nr {} ({}); On nr {} ({})", int(ch.nr), ch.cleanNote, int(chOn.nr), chOn.cleanNote));
            // On still follows the GPU (no NR runtime: off with the reason) and the battery rule (Light: off)
            const Choice cg = Decide(on, low1080, d60, {}, Family(kGtx, L"GTX 1660"));
            Display d60Battery = d60; d60Battery.battery = true;
            const Choice cb = Decide(on, low1080, d60Battery, {}, {});
            check(!cg.nr && cg.cleanNote.rfind(L"off, ", 0) == 0 && !cb.nr && cb.cleanNote == L"off (on battery)",
                  L"Neural Rendering On: off on a GPU without an NR runtime, and on battery (Light)", cg.cleanNote + L" / " + cb.cleanNote);
            const Choice ca = Decide({}, low4k, d4k, {}, {});
            check(ca.predictedMs <= ca.budgetMs && !ca.nr, L"Auto's own plan for a low-bitrate 4K HDR source fits its budget, without Neural Rendering",
                  std::format(L"{}x nr {} {:.1f} of {:.1f} ms", ca.multiplier, int(ca.nr), ca.predictedMs, ca.budgetMs));
            // NR drop-down Off | Auto | Custom (NR T1a): the stored values. NeuralRendering wins when present; absent = the
            // legacy CleanUp (On = Custom, a legacy Auto = Off); option neural_rendering=auto is NR's own Auto
            check(NrFromStored(L"", L"") == kOff && NrFromStored(L"", L"On") == kNrCustom && NrFromStored(L"", L"Auto") == kOff &&
                  NrFromStored(L"", L"Off") == kOff && NrFromStored(L"Auto", L"Auto") == kNrAuto && NrFromStored(L"Custom", L"On") == kNrCustom &&
                  NrFromStored(L"Off", L"Off") == kOff && NrFromStored(L"Auto", L"") == kNrAuto && NrFromStored(L"Custom", L"nonsense") == kNrCustom &&
                  ParseNrMode(L"on", kOff) == kNrCustom && ParseNrMode(L"nonsense", kNrAuto) == kNrAuto &&
                  ParseNeuralRendering(L"Custom", kOff) == kNrCustom && ParseNeuralRendering(L"nonsense", kNrAuto) == kNrAuto,
                  L"NR drop-down: default Off; legacy CleanUp On = Custom, a legacy Auto = Off; NeuralRendering Off / Auto / Custom read first");
            // a CleanUp written later (an older build, a test script) that no longer matches the mirror wins: Off stays off
            check(NrFromStored(L"Custom", L"Off") == kOff && NrFromStored(L"Auto", L"Off") == kOff && NrFromStored(L"Off", L"On") == kNrCustom &&
                  NrFromStored(L"Auto", L"On") == kNrCustom && NrFromStored(L"Custom", L"Auto") == kOff && NrLegacyStr(kNrAuto) == std::wstring(L"Auto") &&
                  ParseNeuralRendering(NrLegacyStr(kNrAuto), kNrCustom) == kOff,
                  L"NR drop-down: a later legacy CleanUp wins over a stale NeuralRendering; an older build reads NR's Auto as Off");
            {   // the page keeps Custom's exact values while its strength is unchanged; another strength drops them
                Settings stored; stored.strength = CleanStrength::Balanced; stored.nrTone = 0.6f; stored.nrStructure = 0.9f;
                Settings same; same.strength = CleanStrength::Balanced; KeepNrExact(same, stored);
                Settings other; other.strength = CleanStrength::Subtle; KeepNrExact(other, stored);
                check(same.nrTone == 0.6f && same.nrStructure == 0.9f && other.nrTone < 0 && other.nrStructure < 0,
                      L"NR drop-down: the page keeps Custom's exact values until another strength is picked");
            }
            {   // the saved words read back: the three modes (with their legacy mirror), Custom's exact values
                bool rt = true;
                for (int m : { kOff, kNrAuto, kNrCustom }) rt = rt && ParseNrMode(NrModeStr(m), -7) == m && NrFromStored(NrModeStr(m), NrLegacyStr(m)) == m;
                rt = rt && ParseNrUnit(NrUnitStr(0.35f)) == 0.35f && ParseNrUnit(NrUnitStr(1.0f)) == 1.0f && ParseNrUnit(L"") < 0 && ParseNrUnit(L"1.5") < 0 &&
                     ParseNrUnit(L"x") < 0 && NrUnitStr(-1.0f).empty();
                check(rt, L"NR drop-down: Off / Auto / Custom and Custom's tone / structure survive a save and load (the words written)");
            }
            {   // what runs: Custom = the strength preset, then the exact values
                Settings cu; cu.cleanUp = kNrCustom; cu.strength = CleanStrength::Subtle;
                float t0 = 0, s0 = 0; NrLook(cu, t0, s0);
                cu.nrTone = 0.25f; float t1 = 0, s1 = 0; NrLook(cu, t1, s1);
                check(t0 == 0.4f && s0 == 0.5f && t1 == 0.25f && s1 == 0.5f,
                      L"NR drop-down: Custom runs its preset and exact values",
                      std::format(L"custom {:.2f}/{:.2f}, exact {:.2f}/{:.2f}", t0, s0, t1, s1));
            }
            // NR Auto presets (W1): the table, the stored words, the option words, the per-content rule
            const NrPreset allP[4] = { NrPreset::Subtle, NrPreset::Balanced, NrPreset::Transformative, NrPreset::Maximum };
            {   // A1: every field of the four presets, against literals written here (not against the table itself)
                const NrDials want[4] = { { 0.5f, 0.55f, 0.7f, 0.3f, 1.0f, 0, 1, true, 1, true }, { 1.0f, 0.55f, 0.7f, 0.3f, 1.0f, 0, 1, true, 1, true },
                                          { 1.0f, 0.85f, 1.0f, 0.25f, 1.0f, 0, 1, true, 1, true }, { 1.0f, 1.0f, 1.0f, 0.5f, 1.3f, 0, 1, true, 1, true } };
                bool ok = kNrSizeNative == 1;
                std::wstring det;
                for (int i = 0; i < 4; ++i) {
                    const NrDials d = NrPresetDials(allP[i]);
                    ok = ok && d.intensity == want[i].intensity && d.tone == want[i].tone && d.structure == want[i].structure && d.skin == want[i].skin &&
                         d.residual == want[i].residual && d.style == want[i].style && d.autoMask == want[i].autoMask && d.temporal == want[i].temporal &&
                         d.size == want[i].size && d.modelB == want[i].modelB;
                    det += std::format(L"{} {}/{}/{}/{} r{} ", NrPresetStr(allP[i]), d.intensity, d.tone, d.structure, d.skin, d.residual);
                }
                check(ok, L"NR presets: the four presets' values exact (every field)", det);
            }
            {   // A2: all six menu entries survive a save and load through the words written (NeuralRendering, CleanUp, NrAutoPreset)
                bool rt = true;
                auto trip = [&](int m, NrPreset p) {
                    int m2 = -7; NrPreset p2 = NrPreset(-1);
                    NrMenuFromStored(NrModeStr(m), NrLegacyStr(m), NrPresetStr(p), m2, p2);
                    return m2 == m && p2 == p;
                };
                rt = rt && trip(kOff, NrPreset::Maximum) && trip(kNrCustom, NrPreset::Subtle);   // the preset survives Off and Custom
                for (NrPreset p : allP) rt = rt && trip(kNrAuto, p);
                check(rt, L"NR presets: Off, the four Auto presets and Custom survive a save and load (the words written)");
            }
            {   // A3: a stored Auto from before the presets (no NrAutoPreset) = Auto - Balanced; an unknown preset word = Balanced
                int m = -7; NrPreset p = NrPreset::Maximum; NrMenuFromStored(L"Auto", L"Auto", L"", m, p);
                int m2 = -7; NrPreset p2 = NrPreset::Maximum; NrMenuFromStored(L"Auto", L"Auto", L"nonsense", m2, p2);
                check(m == kNrAuto && p == NrPreset::Balanced && m2 == kNrAuto && p2 == NrPreset::Balanced && Settings{}.nrPreset == NrPreset::Balanced,
                      L"NR presets: a stored Auto without a preset reads as Auto - Balanced (also an unknown word; the default)");
            }
            {   // A4: the legacy CleanUp mirror is "Auto" for every preset, and NrFromStored keeps them as Auto
                bool ok = true;
                for (NrPreset p : allP) { int m = -7; NrPreset q = NrPreset(-1); NrMenuFromStored(L"Auto", NrLegacyStr(kNrAuto), NrPresetStr(p), m, q);
                                          ok = ok && NrLegacyStr(kNrAuto) == std::wstring(L"Auto") && m == kNrAuto && NrFromStored(L"Auto", L"Auto") == kNrAuto && q == p; }
                check(ok, L"NR presets: the legacy CleanUp mirror is Auto for every preset and reads back as Auto");
            }
            {   // A5: the per-content rule, classes 0 / 1 / 1+CG / 2 / 3 / 4 x the four presets
                struct Cls { int c; bool cg; } cls[6] = { { 0, false }, { 1, false }, { 1, true }, { 2, false }, { 3, false }, { 4, false } };
                bool ok = true; std::wstring bad;
                for (const Cls& k : cls)
                    for (NrPreset p : allP) {
                        const NrAutoChoice a = NrAutoPick(p, k.c, k.cg);
                        const bool handDrawn = k.c == 1 && !k.cg;
                        const bool wantOn = !handDrawn || p == NrPreset::Maximum;
                        const bool cell = a.on == wantOn && a.d == NrPresetDials(p) && a.why && *a.why;
                        if (!cell) bad += std::format(L"class {}{} {} ", k.c, k.cg ? L"+CG" : L"", NrPresetStr(p));
                        ok = ok && cell;
                    }
                const NrAutoChoice mx = NrAutoPick(NrPreset::Maximum, 1, false);
                ok = ok && mx.on && mx.d.intensity == 1.0f && mx.d.tone == 1.0f && mx.d.structure == 1.0f && mx.d.skin == 0.5f && mx.d.residual == 1.3f;
                check(ok, L"NR presets: hand-drawn animation runs only Maximum (its exact dials); every other class runs the preset", bad);
            }
            {   // W3: the filter's NR wiring (PushMpcNrWire.h): fill only for an Auto preset, SameGraph / GraphKey see every dial
                auto core = [](bool nrOn, bool nrAuto, NrPreset p, bool feat) { PushCoreSettings s{}; s.structSize = sizeof(s); s.nr = nrOn ? 1 : 0;
                                                                               s.nrTone = 0.4f; s.nrStructure = 0.5f; pm::NrFillCore(s, nrAuto, NrPresetDials(p), feat); return s; };
                bool fillOk = true;
                for (NrPreset p : { NrPreset::Subtle, NrPreset::Balanced, NrPreset::Transformative, NrPreset::Maximum }) {
                    const PushCoreSettings s = core(true, true, p, true);
                    const NrDials d = NrPresetDials(p);
                    const pushmpc::eabi::NrResolved r = pushmpc::eabi::ResolveNr(s);
                    fillOk = fillOk && (s.extMask & PUSHCORE_EXT_NR_DIALS) && s.nrTone == d.tone && s.nrStructure == d.structure && s.nrIntensity == d.intensity &&
                             s.nrSkin == d.skin && s.nrResidualTotal == d.residual && s.nrStyle == 0 && s.nrAutoMask == 1 && s.nrTemporal == 1 &&
                             s.nrSize == PUSHCORE_NR_SIZE_NATIVE && s.nrModel == 0 && r.bad == 0 && r.intensity == d.intensity && r.skin == d.skin && r.residual == d.residual;
                }
                check(fillOk, L"W3 NrFillCore: each Auto preset sets the NR extension bit and its exact dials (ResolveNr takes them, nothing out of range)");
                bool restOk = true;
                for (auto s : { core(true, false, NrPreset::Maximum, true), core(false, true, NrPreset::Maximum, true), core(true, false, NrPreset::Maximum, false) })
                    restOk = restOk && s.extMask == 0 && s.nrTone == 0.4f && s.nrStructure == 0.5f && s.nrIntensity == 0.0f && s.nrSize == 0;
                check(restOk, L"W3 NrFillCore: Custom (not an Auto preset, with or without the dials) and NR off keep today's fields (no bit, NrLook's tone / structure)");
                // W3d: an Auto preset on an older core (no dials): the engine's default look, never Custom's (no bit, 1 / 1); every
                // preset gives the same graph there (NrSameDials, NrKeyPart), so a preset change is no rebuild on that core
                bool oldOk = true;
                const PushCoreSettings o0 = core(true, true, NrPreset::Subtle, false);
                for (NrPreset p : { NrPreset::Subtle, NrPreset::Balanced, NrPreset::Transformative, NrPreset::Maximum }) {
                    const PushCoreSettings s = core(true, true, p, false);
                    const pushmpc::eabi::NrResolved r = pushmpc::eabi::ResolveNr(s);
                    oldOk = oldOk && s.extMask == 0 && s.nrTone == 1.0f && s.nrStructure == 1.0f && s.nrIntensity == 0.0f && s.nrSize == 0 &&
                            !r.dials && r.tone == 1.0f && r.structure == 1.0f && pm::NrSameDials(o0, s) && NrKeyPart(o0) == NrKeyPart(s);
                }
                check(oldOk, L"W3d NrFillCore: an Auto preset on a core without the dials runs the engine's default look (no bit, tone / structure 1 / 1 = ResolveNr's defaults), the same graph for every preset");
                const PushCoreSettings base = core(true, true, NrPreset::Balanced, true);
                bool eachOk = pm::NrSameDials(base, base) && NrKeyPart(base) == NrKeyPart(base);
                auto differs = [&](auto set) { PushCoreSettings b = base; set(b); return !pm::NrSameDials(base, b) && !pm::NrSameDials(b, base) && NrKeyPart(base) != NrKeyPart(b); };
                eachOk = eachOk && differs([](PushCoreSettings& b) { b.nrIntensity = 0.5f; }) && differs([](PushCoreSettings& b) { b.nrTone = 0.85f; }) &&
                         differs([](PushCoreSettings& b) { b.nrStructure = 1.0f; }) && differs([](PushCoreSettings& b) { b.nrSkin = 0.25f; }) &&
                         differs([](PushCoreSettings& b) { b.nrStyle = 1; }) && differs([](PushCoreSettings& b) { b.nrAutoMask = 0; }) &&
                         differs([](PushCoreSettings& b) { b.nrResidualTotal = 1.3f; }) && differs([](PushCoreSettings& b) { b.nrTemporal = 0; }) &&
                         differs([](PushCoreSettings& b) { b.nrSize = PUSHCORE_NR_SIZE_REALTIME; }) && differs([](PushCoreSettings& b) { b.nrModel = 1; }) &&
                         differs([](PushCoreSettings& b) { b.extMask = 0; });
                check(eachOk, L"W3 NrSameDials / NrKeyPart: each of the 10 dials alone (and the extension bit) makes another graph and another key");
                const PushCoreSettings sub = core(true, true, NrPreset::Subtle, true);
                PushCoreSettings offA = core(false, true, NrPreset::Subtle, true), offB = core(false, true, NrPreset::Maximum, true);
                offB.nrTone = 0.9f;
                check(!pm::NrSameDials(sub, base) && pm::NrSameDials(offA, offB) && NrKeyPart(offA).empty(),
                      L"W3: Subtle <-> Balanced is another graph; with NR off the dials do not matter");
                // W4a: every preset -> preset change is another graph (SameGraph false: the change reaches pushcore's live path)
                // and differs only in the look dials (intensity / tone / structure / skin / residual): temporal, size, model,
                // style, mask and the bit are equal, so the preset table never asks pushcore for a rebuild (W2d measured
                // Subtle -> Balanced live, not re-run here). Custom (no bit) <-> a preset differs in the bit: pushcore decides,
                // W2d measured model B -> A and temporal on -> off as NEEDS_REBUILD (not re-run here)
                bool liveOk = true; std::wstring liveBad;
                const NrPreset allP[] = { NrPreset::Subtle, NrPreset::Balanced, NrPreset::Transformative, NrPreset::Maximum };
                for (NrPreset a : allP)
                    for (NrPreset b : allP) {
                        if (a == b) continue;
                        const PushCoreSettings pa = core(true, true, a, true), pb = core(true, true, b, true);
                        const bool one = !pm::NrSameDials(pa, pb) && pa.nrTemporal == pb.nrTemporal && pa.nrSize == pb.nrSize && pa.nrModel == pb.nrModel &&
                                         pa.nrStyle == pb.nrStyle && pa.nrAutoMask == pb.nrAutoMask && pa.extMask == pb.extMask;
                        if (!one && liveBad.empty()) liveBad = std::format(L"{} -> {}", NrPresetStr(a), NrPresetStr(b));
                        liveOk = liveOk && one;
                    }
                const PushCoreSettings cust = core(true, false, NrPreset::Balanced, true);
                liveOk = liveOk && !pm::NrSameDials(cust, base) && !pm::NrSameDials(base, cust);
                check(liveOk, L"W4a: preset <-> preset differs only in live dials (another graph, same temporal / size / model); Custom <-> preset differs in the bit", liveBad);
            }
            {   // W4a: the page's Neural Rendering combo (Off, 4 presets, Custom) both ways; Off / Custom keep the stored
                // preset, also on a second Apply (Maximum applied, then Off applied: Maximum stays); Custom's strength
                // words never reuse a preset name (Light / Medium / Strong; the stored words still read)
                bool pageOk = true;
                for (int idx = 0; idx <= 5; ++idx) {
                    int m = -7; NrPreset p = NrPreset::Subtle;
                    NrFromPageIndex(idx, NrPreset::Transformative, m, p);
                    pageOk = pageOk && NrPageIndex(m, p) == idx && (idx >= 1 && idx <= 4 ? m == kNrAuto && p == NrPreset(idx - 1) : p == NrPreset::Transformative);
                }
                pageOk = pageOk && NrPageIndex(kOff, NrPreset::Maximum) == 0 && NrPageIndex(kNrCustom, NrPreset::Subtle) == kNrPageCustom && NrPageIndex(kNrAuto, NrPreset::Maximum) == 4;
                int m1 = kOff; NrPreset stored = NrPreset::Balanced, p1 = stored;
                NrFromPageIndex(4, stored, m1, p1); stored = p1;           // Maximum applied
                int m2 = kNrAuto; NrPreset p2 = NrPreset::Balanced;
                NrFromPageIndex(0, stored, m2, p2);                        // then Off applied (a fresh Read: preset from storage)
                int m3 = kOff; NrPreset p3 = NrPreset::Balanced;
                NrFromPageIndex(kNrPageCustom, p2, m3, p3);                // then Custom applied
                pageOk = pageOk && m1 == kNrAuto && p1 == NrPreset::Maximum && m2 == kOff && p2 == NrPreset::Maximum && m3 == kNrCustom && p3 == NrPreset::Maximum;
                constexpr NrPreset kNone = NrPreset(-1);
                // W4d: the user's words (no "Auto - "), distinct, the presets' own words, never a strength label
                const wchar_t* const wantLabel[6] = { L"Off", L"Subtle", L"Balanced", L"Transformative", L"Maximum", L"Custom" };
                bool labelOk = std::wstring(NrPageLabel(6)) == L"Off" && std::wstring(NrPageLabel(-1)) == L"Off";
                std::wstring labels;
                for (int i = 0; i <= 5; ++i) {
                    labels += (i ? L" / " : L"") + std::wstring(NrPageLabel(i));
                    labelOk = labelOk && std::wstring(NrPageLabel(i)) == wantLabel[i];
                    for (int j = 0; j < i; ++j) labelOk = labelOk && std::wstring(NrPageLabel(i)) != NrPageLabel(j);
                    for (CleanStrength cs : { CleanStrength::Subtle, CleanStrength::Balanced, CleanStrength::Strong }) labelOk = labelOk && std::wstring(NrPageLabel(i)) != StrengthLabel(cs);
                    if (i >= 1 && i <= 4) labelOk = labelOk && std::wstring(NrPageLabel(i)) == NrPresetStr(NrPreset(i - 1)) && ParseNrPreset(NrPageLabel(i), kNone) == NrPreset(i - 1);
                }
                pageOk = pageOk && labelOk;
                bool wordsOk = true;
                for (CleanStrength cs : { CleanStrength::Subtle, CleanStrength::Balanced, CleanStrength::Strong })
                    wordsOk = wordsOk && ParseNrPreset(StrengthLabel(cs), kNone) == kNone && ParseStrength(StrengthLabel(cs)) == cs && ParseStrength(StrengthStr(cs)) == cs;
                wordsOk = wordsOk && ParseStrength(L"light") == CleanStrength::Subtle && ParseStrength(L"MEDIUM") == CleanStrength::Balanced && ParseStrength(L"x") == CleanStrength::Strong &&
                          std::wstring(StrengthStr(CleanStrength::Subtle)) == L"Subtle";   // the stored word is unchanged (older builds read it)
                check(pageOk && wordsOk, L"W4a page: Neural Rendering combo Off / 4 presets / Custom both ways (W4d: shown as the user's words, no \"Auto - \"), Off and Custom keep the stored preset (Maximum then Off); strength words Light / Medium / Strong",
                      std::format(L"page {} labels {} [{}] words {} (m2 {} p2 {})", int(pageOk), int(labelOk), labels, int(wordsOk), m2, NrPresetStr(p2)));
            }
            {   // A6: the option words (neural_rendering): modes, preset words bare and as auto-<preset>, bad words keep both
                auto menu = [](const wchar_t* w, int m0, NrPreset p0, int wm, NrPreset wp) { int m = m0; NrPreset p = p0; ParseNrMenu(w, m, p); return m == wm && p == wp; };
                const bool ok = menu(L"maximum", kOff, NrPreset::Balanced, kNrAuto, NrPreset::Maximum) && menu(L"Auto-Subtle", kNrCustom, NrPreset::Balanced, kNrAuto, NrPreset::Subtle) &&
                                menu(L"auto", kOff, NrPreset::Transformative, kNrAuto, NrPreset::Transformative) && menu(L"custom", kNrAuto, NrPreset::Maximum, kNrCustom, NrPreset::Maximum) &&
                                menu(L"on", kOff, NrPreset::Subtle, kNrCustom, NrPreset::Subtle) && menu(L"off", kNrAuto, NrPreset::Subtle, kOff, NrPreset::Subtle) &&
                                menu(L"auto-foo", kNrCustom, NrPreset::Subtle, kNrCustom, NrPreset::Subtle) && menu(L"auto-", kNrCustom, NrPreset::Subtle, kNrCustom, NrPreset::Subtle) &&
                                menu(L"nonsense", kNrAuto, NrPreset::Maximum, kNrAuto, NrPreset::Maximum) && ParseNrPreset(L"x", NrPreset::Subtle) == NrPreset::Subtle &&
                                ParseNrMode(L"maximum", kOff) == kOff;   // ParseNrMode itself unchanged
                check(ok, L"NR presets: neural_rendering words (modes, presets, auto-<preset>); unknown words keep mode and preset");
            }
            {   // an Import keeps PushFPS's exact tone / structure while the page's strength is the imported one; another strength drops them
                const NrImported in{ true, NearestStrength(0.55f, 0.65f), 0.55f, 0.65f };
                Settings stored; stored.strength = in.strength;   // nothing exact stored yet
                Settings same; same.strength = in.strength; KeepNrExact(same, stored); KeepNrImported(same, in);
                Settings other; other.strength = in.strength == CleanStrength::Strong ? CleanStrength::Subtle : CleanStrength::Strong; KeepNrExact(other, stored); KeepNrImported(other, in);
                Settings none; none.strength = in.strength; KeepNrExact(none, stored); KeepNrImported(none, NrImported{});
                check(same.nrTone == 0.55f && same.nrStructure == 0.65f && other.nrTone < 0 && other.nrStructure < 0 && none.nrTone < 0,
                      L"NR drop-down: an Import keeps PushFPS's exact tone / structure until another strength is picked",
                      std::format(L"{:.2f}/{:.2f} other {:.2f}", same.nrTone, same.nrStructure, other.nrTone));
            }
            {   // Import -> Apply uses the import up: the saved exact values still read back, but after another strength is applied,
                // going back to the imported strength no longer restores PushFPS's values (an uncleared import would)
                NrImported in{ true, NearestStrength(0.55f, 0.65f), 0.55f, 0.65f };
                const NrImported kept = in;
                Settings none; none.strength = in.strength;                                     // nothing exact stored yet
                Settings page; page.strength = in.strength; KeepNrExact(page, none); KeepNrImported(page, in);
                Settings stored = page; NrImportApplied(in);                                    // Apply: saved, import used up
                const CleanStrength imp = kept.strength;                                         // the cleared import no longer names it
                Settings again; again.strength = imp; KeepNrExact(again, stored); KeepNrImported(again, in);
                Settings other; other.strength = imp == CleanStrength::Strong ? CleanStrength::Subtle : CleanStrength::Strong;
                KeepNrExact(other, stored); KeepNrImported(other, in); stored = other;          // another strength applied
                Settings back; back.strength = imp; KeepNrExact(back, stored); KeepNrImported(back, in);
                Settings backOld; backOld.strength = imp; KeepNrExact(backOld, stored); KeepNrImported(backOld, kept);
                check(page.nrTone == 0.55f && !in.valid && again.nrTone == 0.55f && again.nrStructure == 0.65f && back.nrTone < 0 && back.nrStructure < 0 &&
                      backOld.nrTone == 0.55f,
                      L"NR drop-down: Apply uses up an Import (saved values stay; another strength and back drops them)",
                      std::format(L"again {:.2f}/{:.2f} back {:.2f}/{:.2f} uncleared {:.2f}", again.nrTone, again.nrStructure, back.nrTone, back.nrStructure, backOld.nrTone));
            }
            {   // the general Auto never turns NR on: both presets, at low bitrate with headroom (1080p and 4K)
                Settings sm; sm.preset = AutoPreset::Smoothness;
                const Choice v1 = Decide({}, low1080, d60, {}, {}), s1 = Decide(sm, low1080, d60, {}, {});
                const Choice v4 = Decide({}, low4k, d4k, {}, {}), s4 = Decide(sm, low4k, d4k, {}, {});
                check(!v1.nr && !s1.nr && !v4.nr && !s4.nr, L"NR drop-down Off: the general Auto never turns it on (Prefer visuals and Prefer smoothness, 1080p and 4K)",
                      std::format(L"{} {} {} {}", int(v1.nr), int(s1.nr), int(v4.nr), int(s4.nr)));
                // W3b: NR's own Auto runs its preset while the content is still measuring (class 0); Custom runs its own look
                // (no preset dials); both off without an NR runtime and on battery (Light)
                Settings na; na.cleanUp = kNrAuto;
                Settings nc; nc.cleanUp = kNrCustom;
                const Choice a1 = Decide(na, low1080, d60, {}, {});
                const Choice c1 = Decide(nc, low1080, d60, {}, {});
                const Choice cg = Decide(nc, low1080, d60, {}, Family(kGtx, L"GTX 1660"));
                const Choice cb = Decide(nc, low1080, d60Battery, {}, {});
                const Choice ag = Decide(na, low1080, d60, {}, Family(kGtx, L"GTX 1660"));
                const Choice ab = Decide(na, low1080, d60Battery, {}, {});
                check(a1.nr && a1.nrAuto && a1.nrDials == NrPresetDials(NrPreset::Balanced) && a1.cleanNote == L"on, Balanced (content still measuring)" &&
                      c1.nr && !c1.nrAuto && c1.cleanNote == L"on" && !cg.nr && cg.cleanNote.rfind(L"off, ", 0) == 0 && !cb.nr && cb.cleanNote == L"off (on battery)" &&
                      !ag.nr && !ag.nrAuto && ag.cleanNote.rfind(L"off, ", 0) == 0 && !ab.nr && !ab.nrAuto && ab.cleanNote == L"off (on battery)",
                      L"NR drop-down Auto: runs the preset while measuring (Custom: own look); off without NR runtime / on battery",
                      a1.cleanNote + L" / " + c1.cleanNote + L" / " + cg.cleanNote + L" / " + cb.cleanNote + L" / " + ag.cleanNote + L" / " + ab.cleanNote);
                // W3d: a core without the NR dials: Auto's note says the engine's default look (also with the cut hold's why);
                // Custom's note, the multiplier and the cost are unchanged; an off note keeps the preset name
                Gpu gOld; gOld.nrDials = false;
                const Choice ao = Decide(na, low1080, d60, {}, gOld), co = Decide(nc, low1080, d60, {}, gOld);
                Source heldSrc = low1080; heldSrc.contentClass = 1; heldSrc.nrCut = 1;
                Source offSrc = low1080; offSrc.contentClass = 1; offSrc.nrCut = 2;
                const Choice ah = Decide(na, heldSrc, d60, {}, gOld), af = Decide(na, offSrc, d60, {}, gOld);
                check(ao.nr && ao.nrAuto && !ao.nrCoreDials && a1.nrCoreDials &&
                      ao.cleanNote == L"on, engine default look (this engine cannot take preset settings; content still measuring)" &&
                      ao.multiplier == a1.multiplier && ao.predictedMs == a1.predictedMs && co.cleanNote == L"on" && co.nr && !co.nrAuto &&
                      ah.nr && ah.cleanNote == L"on, engine default look (this engine cannot take preset settings; hand-drawn animation measured: off at the next scene cut)" &&
                      !af.nr && af.cleanNote.rfind(L"off, Balanced: hand-drawn animation, switched off at a scene cut", 0) == 0,
                      L"W3d NR Auto on a core without the preset dials: on with the engine's default look, said plainly (Custom and off notes as before)",
                      ao.cleanNote + L" / " + ah.cleanNote + L" / " + af.cleanNote + L" / " + co.cleanNote);
                // W4a: until NR is measured here, an Auto preset at the source's own size (dials core) counts the 1080p prior x the
                // size scale (W4f: NrSizeScale, 4K x3), never below the prior (720p: x1); Custom and the old core keep it; a learned
                // 1080p cost scales across classes by the same curve (W4g: 4K x3, was the pixel ratio x4)
                // W4f: the 720p arms with Sharper Off (d60's target enlarges 720p to 1440p and NR then works on the SR output:
                // the W4f row below); here they keep a 720p-size plan
                Source s720 = low1080; s720.w = 1280; s720.h = 720;
                Settings naOff = na; naOff.sharper = kOff;
                const Choice n4 = Decide(na, low4k, d4k, {}, {}), n1 = Decide(na, low1080, d60, {}, {}), n7 = Decide(naOff, s720, d60, {}, {});
                const Choice o4 = Decide(na, low4k, d4k, {}, gOld), c4 = Decide(nc, low4k, d4k, {}, {});
                Costs learned; learned.learnedNr = true; learned.nrMs = 5.0;
                const Choice l4 = Decide(na, low4k, d4k, learned, {});
                const Choice w4 = Decide(na, low4k, d4k, {}, Family(kRtx30, L"RTX 3060"));
                const Choice w1 = Decide(na, low1080, d60, {}, Family(kRtx30, L"RTX 3060"));
                const double base1 = n1.nrCountedMs;
                // W4f: the 4K prior is 3x (measured 2.84x, NRT1), was 4x
                check(base1 > 0 && n4.nr && std::abs(n4.nrCountedMs - 3.0 * base1) < 1e-9 && std::abs(n7.nrCountedMs - base1) < 1e-9 &&
                      o4.nr && std::abs(o4.nrCountedMs - base1) < 1e-9 && c4.nr && std::abs(c4.nrCountedMs - base1) < 1e-9 && l4.nr && std::abs(l4.nrCountedMs - 5.0 * 3.0) < 1e-9 &&
                      (!w4.nr || w4.nrCountedMs >= w1.nrCountedMs * 3.0 - 1e-9),
                      L"W4a NR cost: an Auto preset at native size counts the prior x the size scale (W4f: 4K x3, 720p x1, never below); Custom / old core x1; an old learned NrMs x the size scale too",
                      std::format(L"1080p {:.2f} 4K {:.2f} 720p {:.2f} old {:.2f} custom {:.2f} learned {:.2f} | 4K plan x{} {:.2f}/{:.2f} ms (old core x{}) | RTX 30 4K nr {} {:.2f} ms x{} {:.2f}/{:.2f} ms '{}'",
                                  base1, n4.nrCountedMs, n7.nrCountedMs, o4.nrCountedMs, c4.nrCountedMs, l4.nrCountedMs, n4.multiplier, n4.predictedMs, n4.budgetMs, o4.multiplier,
                                  int(w4.nr), w4.nrCountedMs, w4.multiplier, w4.predictedMs, w4.budgetMs, w4.cleanNote));
                {   // NRS5: case B, native 4K 59.94p HDR10, Smoother Auto + NR Auto Balanced, with the learned stores NRS4's filter runs
                    // had (4K class 0.839 / 1.034 ms per Mpx at 8.294 Mpx: both under-read the graph's NR, harness 60p p95 11.59 ms):
                    // the plan counts NR at no less than the prior x the size scale (12.0 ms at 4K on RTX 50), so frame generation
                    // stays off beside NR at 143.936 / 119.88 / 240 Hz in both presets (it opened DLSS-G 2x and stepped down at run
                    // time); also a learned 1080p NrMs below the prior. Case A (23.976p): every store picks as the priors do (only 240 Hz
                    // Prefer visuals with the 0.839 store changed, x4 -> x3: it was planned on the under-read NR).
                    const Source b60{ 3840, 2160, 60000.0 / 1001, true, 0.10, true };
                    Source a24 = b60; a24.fps = 24000.0 / 1001;
                    auto store = [](double per) { Costs k; for (int t = 0; t < 2; ++t) { k.nrPerMpx[2][t] = per; k.nrLearnedAt[2][t] = true; k.nrAtMpx[2][t] = 3840.0 * 2160 / 1e6; } return k; };
                    Costs old1080; old1080.learnedNr = true; old1080.nrMs = 3.0;
                    const Costs stores[4] = { Costs{}, store(0.839), store(1.034), old1080 };
                    bool okB = true; std::wstring dB, dA, dAp;
                    for (double hz : { 143.936, 119.88, 239.96 })
                        for (AutoPreset p : { AutoPreset::Visuals, AutoPreset::Smoothness })
                            for (int k = 0; k < 4; ++k) {
                                const Display dd{ L"4K HDR", hz, 3840, 2160, true };
                                Settings ss = na; ss.preset = p;
                                const Choice b = Decide(ss, b60, dd, stores[k], {}), a = Decide(ss, a24, dd, stores[k], {});
                                okB = okB && b.nr && b.multiplier == 1 && b.nrCountedMs >= 11.6;
                                dB += std::format(L"{}{:.0f}/{}/{} x{} nr {:.2f} {:.1f}of{:.1f}", dB.empty() ? L"" : L"; ", hz, int(p), k, b.multiplier, b.nrCountedMs, b.predictedMs, b.budgetMs);
                                dA += std::format(L"{}x{}{}", dA.empty() ? L"" : L",", a.multiplier, a.nr ? L"n" : L"-");
                                dAp += std::format(L" {:.1f}/{:.1f}", a.predictedMs, a.budgetMs);
                            }
                    check(okB, L"NRS5 case B: 4K 59.94p NR Balanced, learned NR under-read: NR >= prior x size, FG off (3 rates, 2 presets)", dB);
                    check(dA == L"x3n,x3n,x3n,x3n,x6n,x6n,x6n,x6n,x3n,x3n,x3n,x3n,x5n,x5n,x5n,x5n,x3n,x3n,x3n,x3n,x10n,x10n,x10n,x10n", L"NRS5 case A: 4K 23.976p NR Balanced: every store picks as the priors do (3 rates, 2 presets)", dA + L" |" + dAp);
                    // NRS6: the NR floor only where the NR prior is measured (RTX 50); elsewhere a learned value x kNrLearnedUnderRead
                    // (1.25), with none the prior x the size scale. 1.034 ms per Mpx at 8.2944 Mpx = 8.576 ms -> 10.72 (RTX 40 / RDNA3),
                    // 12.0 on RTX 50 (the floor); no store: RTX 40 4.0 x 1.5 x 3 = 18.0, RDNA3 30 x 3 = 90.0 (the prior x the size)
                    const Display d144{ L"4K HDR", 143.936, 3840, 2160, true };
                    const Gpu g40 = Family(kRtx40, L"RTX 4090"), gr3 = Family(kRdna3, L"RX 7900");
                    const Choice f50 = Decide(na, b60, d144, stores[2], {}), f40 = Decide(na, b60, d144, stores[2], g40), fr3 = Decide(na, b60, d144, stores[2], gr3);
                    const Choice p40 = Decide(na, b60, d144, {}, g40), pr3 = Decide(na, b60, d144, {}, gr3);
                    const double l4k = 1.034 * 3840.0 * 2160 / 1e6;
                    check(f50.nr && std::abs(f50.nrCountedMs - 12.0) < 1e-9 && f40.nr && std::abs(f40.nrCountedMs - l4k * 1.25) < 1e-9 &&
                          fr3.nr && std::abs(fr3.nrCountedMs - l4k * 1.25) < 1e-9 && std::abs(p40.nrCountedMs - 18.0) < 1e-9 && std::abs(pr3.nrCountedMs - 90.0) < 1e-9,
                          L"NRS6 NR floor only on RTX 50 (measured prior); RTX 40 / RDNA3 plan learned x 1.25; no store: prior x size",
                          std::format(L"RTX 50 {:.3f} RTX 40 {:.3f} RDNA3 {:.3f} (learned x1.25 {:.3f}) | priors RTX 40 {:.3f} RDNA3 {:.3f}", f50.nrCountedMs, f40.nrCountedMs, fr3.nrCountedMs, l4k * 1.25, p40.nrCountedMs, pr3.nrCountedMs));
                    {   // NRS6 margin gate: FG beside NR needs kNrFgMargin4kMs x pixFg (2.5 ms at 4K) spare at every fit test, waived for the
                        // running tier. RTX 40 (learned NR x 1.25), 4K 59.94p NR Balanced, 143.936 Hz, Prefer visuals: learned 0.75 ms per Mpx
                        // (NR 7.78 ms): DLSS-G 2x 12.2 + 1 (fixed refresh) fits 14.18 without the margin, not with it -> x1; 0.60 (6.22 ms):
                        // DLSS-G 2x 10.6 + 1 + 2.5 fits -> stays x2; 0.80 (x1 by the margin alone: 12.7 + 1 + 2.5 = 16.2 > 14.18 + the 1.5 tier hold)
                        // with DLSS-G q0 2x running: waived -> x2 (only the waiver keeps it; the plan fits without the margin). Case A (23.976p) above: no pick changed by the margin.
                        Costs run80 = store(0.80); run80.fgRunningMethod = int(FgMethod::Dlssg); run80.fgRunningQ = 0; run80.fgRunningMult = 2;
                        const Choice m75 = Decide(na, b60, d144, store(0.75), g40), m60 = Decide(na, b60, d144, store(0.60), g40), w80 = Decide(na, b60, d144, run80, g40);
                        check(m75.nr && m75.multiplier == 1 && m75.stoppedAt.find(L"beside NR needs 2.5 ms spare") != std::wstring::npos,
                              L"NRS6 margin: FG beside NR that fits only without the 2.5 ms margin stays off (RTX 40, 4K 59.94p, 0.75/Mpx)",
                              std::format(L"x{} {} {:.2f}/{:.2f} | {}", m75.multiplier, FgMethodLabel(m75.fgMethod), m75.predictedMs, m75.budgetMs, m75.stoppedAt.substr(0, 260)));
                        check(m60.nr && m60.multiplier == 2 && m60.fgMethod == FgMethod::Dlssg,
                              L"NRS6 margin: just outside (0.60/Mpx, margin fits) keeps DLSS-G 2x beside NR",
                              std::format(L"x{} {} {:.2f}/{:.2f}", m60.multiplier, FgMethodLabel(m60.fgMethod), m60.predictedMs, m60.budgetMs));
                        check(w80.nr && w80.multiplier == 2 && w80.fgMethod == FgMethod::Dlssg && w80.fgQuality == 0 && w80.predictedMs <= w80.budgetMs,
                              L"NRS6 margin: waived for the running tier (DLSS-G q0 2x running at 0.80/Mpx keeps 2x)",
                              std::format(L"x{} {} q{} {:.2f}/{:.2f}", w80.multiplier, FgMethodLabel(w80.fgMethod), w80.fgQuality, w80.predictedMs, w80.budgetMs));
                    }
                    {   // NRS7 (the user, 12-07): NR's own priority. Visuals (default): NR's work size never moves (FG goes x1 at 4K 59.94p, as NRS5);
                        // Performance: the largest NR size step (native -> 1440p -> 1080p box) that keeps the multiplier the smallest step reaches,
                        // before any multiplier step-down; a step above the running size needs kNrSizeUpSpareMs more (no tier hold / waiver);
                        // Custom / an older core (the engine's own size: no user NR-size setting exists) never move.
                        Settings nap = na; nap.nrPriority = NrPriority::Performance;
                        auto nrPlanAt = [&](const Costs& k, const Gpu& gg, int size, double& ms) {   // what Decide counts for that size
                            const double mpx = NrWorkMpx(3840, 2160, size);
                            double l = 0;
                            if (NrPlanMs(k, mpx, true, l)) ms = NrPriorMeasured(gg.family) ? std::max(l, 4.0 * NrSizeScale(mpx)) : l * kNrLearnedUnderRead;
                            else ms = (gg.family == kRtx40 ? 6.0 : 4.0) * NrSizeScale(mpx);
                        };
                        bool okV = true, okP = true; std::wstring dV, dP;
                        for (AutoPreset p : { AutoPreset::Visuals, AutoPreset::Smoothness })
                            for (int k = 0; k < 3; ++k) {
                                Settings sv = na; sv.preset = p; Settings sp = nap; sp.preset = p;
                                const Choice v = Decide(sv, b60, d144, stores[k], {}), q = Decide(sp, b60, d144, stores[k], {});
                                okV = okV && v.nr && v.multiplier == 1 && v.nrDials.size == kNrSizeNative && v.nrCountedMs >= 11.6;
                                double want = 0; nrPlanAt(stores[k], Gpu{}, q.nrDials.size, want);
                                okP = okP && q.nr && ((q.multiplier >= 2 && q.nrDials.size != kNrSizeNative) || (k > 0 && q.multiplier == 1 && q.nrDials.size == kNrSizeNative)) && std::abs(q.nrCountedMs - want) < 1e-6 &&
                                      (q.multiplier == 1 || q.cleanNote.find(L"NR priority: performance") != std::wstring::npos);
                                dV += std::format(L"{}{}/{} x{} {} {:.2f}", dV.empty() ? L"" : L"; ", int(p), k, v.multiplier, NrSizeLabel(v.nrDials.size), v.nrCountedMs);
                                dP += std::format(L"{}{}/{} x{} {} {} nr {:.2f} (want {:.2f}) {:.1f}of{:.1f}", dP.empty() ? L"" : L"; ", int(p), k, q.multiplier, FgMethodLabel(q.fgMethod),
                                                  NrSizeLabel(q.nrDials.size), q.nrCountedMs, want, q.predictedMs, q.budgetMs);
                            }
                        check(okV, L"NRS7 case B, NR priority Visuals: NR stays native, FG x1 (both presets, 3 stores, 143.936 Hz)", dV);
                        check(okP, L"NRS7 case B, NR priority Performance: FG kept at 2x+ with a smaller NR work size, counted at that size (both presets, 3 stores)", dP);
                        // largest that fits (RTX 40, learned x 1.25): a cheap 1440p class value fits 2x at 1440p -> 1440p, not the 1080p box;
                        // a 4K value that fits 2x at native (0.60/Mpx, NRS6) -> native stays (never lowered when not needed)
                        Costs c1440 = store(1.20); c1440.nrPerMpx[1][1] = c1440.nrPerMpx[1][0] = 0.5; c1440.nrLearnedAt[1][0] = c1440.nrLearnedAt[1][1] = true;
                        c1440.nrAtMpx[1][0] = c1440.nrAtMpx[1][1] = 2560.0 * 1440 / 1e6;
                        const Choice lg = Decide(nap, b60, d144, c1440, g40), ln = Decide(nap, b60, d144, store(0.60), g40);
                        check(lg.multiplier == 2 && lg.nrDials.size == 5 && ln.multiplier == 2 && ln.nrDials.size == kNrSizeNative,
                              L"NRS7 NR Performance takes the largest size that keeps 2x (1440p over the 1080p box; native when native fits)",
                              std::format(L"1440p store x{} {} {:.2f} | 0.60 store x{} {} {:.2f}", lg.multiplier, NrSizeLabel(lg.nrDials.size), lg.nrCountedMs, ln.multiplier, NrSizeLabel(ln.nrDials.size), ln.nrCountedMs));
                        // run time: the measured-cost re-plan (Decide with the in-session learned costs) while DLSS-G q0 2x runs at native and NR
                        // measured 1.20/Mpx (RTX 40): Visuals -> FG x1 (the multiplier is the last rung, NR held); Performance -> 2x kept, NR smaller
                        Costs over = store(0.90); over.nrPerMpx[1][1] = over.nrPerMpx[1][0] = 0.90; over.nrLearnedAt[1][0] = over.nrLearnedAt[1][1] = true; over.nrAtMpx[1][0] = over.nrAtMpx[1][1] = 2560.0 * 1440 / 1e6;   // a 4K-measured class never shrinks below its ms at smaller sizes (W4g), so measure the 1440p class\n                        over.fgRunningMethod = int(FgMethod::Dlssg); over.fgRunningQ = 0; over.fgRunningMult = 2; over.nrRunningSize = kNrSizeNative;
                        const Choice ov = Decide(na, b60, d144, over, g40), op = Decide(nap, b60, d144, over, g40);
                        check(ov.multiplier == 1 && ov.nrDials.size == kNrSizeNative && op.multiplier == 2 && op.fgMethod == FgMethod::Dlssg && op.nrDials.size != kNrSizeNative,
                              L"NRS7 run time over budget: NR Visuals steps FG down (NR held); NR Performance lowers NR's size and keeps DLSS-G 2x",
                              std::format(L"visuals x{} {} {:.2f}/{:.2f} | performance x{} {} {} {:.2f}/{:.2f}", ov.multiplier, NrSizeLabel(ov.nrDials.size), ov.predictedMs, ov.budgetMs,
                                          op.multiplier, FgMethodLabel(op.fgMethod), NrSizeLabel(op.nrDials.size), op.predictedMs, op.budgetMs));
                        // hysteresis: 0.55/Mpx (native fits 2x from scratch, < 1.5 ms spare) -> native; running 1440p 2x -> stays 1440p
                        Costs hy = store(0.55); hy.fgRunningMethod = int(FgMethod::Dlssg); hy.fgRunningQ = 0; hy.fgRunningMult = 2; hy.nrRunningSize = 5;
                        const Choice h0 = Decide(nap, b60, d144, store(0.55), g40), h1 = Decide(nap, b60, d144, hy, g40);
                        check(h0.multiplier == 2 && h0.nrDials.size == kNrSizeNative && h1.multiplier == 2 && h1.nrDials.size == 5,
                              L"NRS7 hysteresis: native needs 1.5 ms more spare above a running 1440p (stays 1440p; native from scratch)",
                              std::format(L"fresh x{} {} {:.2f}/{:.2f} | running 1440p x{} {} {:.2f}/{:.2f}", h0.multiplier, NrSizeLabel(h0.nrDials.size), h0.predictedMs, h0.budgetMs,
                                          h1.multiplier, NrSizeLabel(h1.nrDials.size), h1.predictedMs, h1.budgetMs));
                        // the engine's own size (Custom; an older core): never moved by NR Performance
                        Settings ncp = nc; ncp.nrPriority = NrPriority::Performance;
                        const Choice cv = Decide(nc, b60, d144, {}, {}), cp = Decide(ncp, b60, d144, {}, {});
                        Gpu gO; gO.nrDials = false;
                        const Choice ov2 = Decide(na, b60, d144, {}, gO), op2 = Decide(nap, b60, d144, {}, gO);
                        check(cp.multiplier == cv.multiplier && cp.nrCountedMs == cv.nrCountedMs && cp.predictedMs == cv.predictedMs &&
                              op2.multiplier == ov2.multiplier && op2.nrCountedMs == ov2.nrCountedMs && op2.nrDials.size == ov2.nrDials.size,
                              L"NRS7 the engine's own NR size (Custom, an older core) is never moved by NR priority Performance",
                              std::format(L"custom x{} {:.2f} / x{} {:.2f} | old core x{} {:.2f} / x{} {:.2f}", cv.multiplier, cv.nrCountedMs, cp.multiplier, cp.nrCountedMs, ov2.multiplier, ov2.nrCountedMs, op2.multiplier, op2.nrCountedMs));
                        check(ParseNrPriority(L"Performance", NrPriority::Visuals) == NrPriority::Performance && ParseNrPriority(L"visuals", NrPriority::Performance) == NrPriority::Visuals &&
                              ParseNrPriority(L"x", NrPriority::Visuals) == NrPriority::Visuals && Settings{}.nrPriority == NrPriority::Visuals &&
                              std::wstring(NrPriorityStr(NrPriority::Performance)) == L"Performance",
                              L"NRS7 NrPriority: default Visuals; Visuals / Performance parse and print", L"");
                        // info: case A (23.976p) under NR Performance (NR may shrink to gain a multiplier step: the orchestrator's call)
                        std::wstring dAP;
                        for (double hz : { 143.936, 119.88, 239.96 })
                            for (AutoPreset p : { AutoPreset::Visuals, AutoPreset::Smoothness }) {
                                const Display dd{ L"4K HDR", hz, 3840, 2160, true };
                                Settings sp = nap; sp.preset = p;
                                const Choice a = Decide(sp, a24, dd, {}, {});
                                dAP += std::format(L"{}{:.0f}/{} x{} {}", dAP.empty() ? L"" : L"; ", hz, int(p), a.multiplier, NrSizeLabel(a.nrDials.size));
                            }
                        check(true, L"NRS7 info: case A 23.976p under NR priority Performance (priors)", dAP);
                    }
                }
                {   // W4f: NR works on the SR output (SR -> NR): a 1080p source with SR to a 4K display plans a preset at 4K
                    // (3x the 1080p prior; before W4f: x1); Custom (Realtime: the 4K output fits 1920x1080) and Sharper Off
                    // (no SR: the source) unchanged; an old learned NrMs x the size scale at 4K (x3); a 720p source with SR to 4K, Custom: x1.
                    // The size scale: 1080p..4K r^(ln3/ln4), linear above 4K, never below 1
                    Settings nOff = na; nOff.sharper = kOff;
                    const Choice sb = Decide(na, low1080, d4k, {}, {}), sc = Decide(nc, low1080, d4k, {}, {}), so = Decide(nOff, low1080, d4k, {}, {});
                    const Choice sl = Decide(na, low1080, d4k, learned, {}), s7 = Decide(nc, s720, d4k, {}, {});
                    // 720p on the 1080p display: SR to 2560x1440 (the target), NR at 1440p: Balanced 4 x 1.5778, the old NrMs
                    // 3.992 x the size scale at 1440p, Custom 1920x1080 (x1) (NRS5: Decide plans a learned value never below the prior x the size scale: the default 4.0 here)
                    Costs leg7; leg7.learnedNr = true; leg7.nrMs = 3.992;
                    const Choice t7 = Decide(na, s720, d60, {}, {}), tl = Decide(na, s720, d60, leg7, {}), tc = Decide(nc, s720, d60, {}, {});
                    const double k1440 = NrSizeScale(2560.0 * 1440 / 1e6), k4 = NrSizeScale(8.2944), k5 = NrSizeScale(5120.0 * 2880 / 1e6), k8 = NrSizeScale(7680.0 * 4320 / 1e6);
                    check(sb.nr && sb.sr && sb.outW == 3840 && std::abs(sb.nrCountedMs - 3.0 * base1) < 1e-9 && sc.nr && std::abs(sc.nrCountedMs - base1) < 1e-9 &&
                          so.nr && !so.sr && std::abs(so.nrCountedMs - base1) < 1e-9 && sl.nr && std::abs(sl.nrCountedMs - 5.0 * 3.0) < 1e-9 &&
                          s7.nr && s7.sr && std::abs(s7.nrCountedMs - base1) < 1e-9 && std::abs(NrWorkMpx(3840, 2160, kNrSizeRealtime) - 2.0736) < 1e-9 &&
                          std::abs(k1440 - std::pow(16.0 / 9.0, 0.7924812503605781)) < 1e-9 && std::abs(k4 - 3.0) < 1e-9 && std::abs(k5 - 3.0 * (64.0 / 9.0) / 4.0) < 1e-9 &&
                          std::abs(k8 - 12.0) < 1e-9 && NrSizeScale(0.9216) == 1.0 &&
                          t7.nr && t7.outH == 1440 && std::abs(t7.nrCountedMs - base1 * k1440) < 1e-9 && tl.nr && std::abs(tl.nrCountedMs - std::max(3.992, Costs{}.nrMs) * k1440) < 1e-9 &&
                          tc.nr && std::abs(tc.nrCountedMs - base1) < 1e-9,
                          L"W4f NR after SR: 1080p + SR to 4K + Balanced plans the 4K class (3x); Custom / Sharper Off / 720p Custom unchanged; 720p + SR to 1440p plans 1440p; size scale 1440p..8K",
                          std::format(L"Balanced {:.4f} (sr {} {}x{}) Custom {:.4f} SR off {:.4f} (sr {}) learned {:.4f} 720p Custom {:.4f} | 720p->{}p Balanced {:.4f} old NrMs {:.4f} Custom {:.4f} | scale 1440p {:.4f} 4K {:.4f} 5K {:.4f} 8K {:.4f}",
                                      sb.nrCountedMs, int(sb.sr), sb.outW, sb.outH, sc.nrCountedMs, so.nrCountedMs, int(so.sr), sl.nrCountedMs, s7.nrCountedMs,
                                      t7.outH, t7.nrCountedMs, tl.nrCountedMs, tc.nrCountedMs, k1440, k4, k5, k8));
                }
                {   // W4g: a learned NR value planned in another work-size class scales its measured ms by the prior's size curve
                    // (NrSizeCurve: NrSizeScale above 1080p, pixels at or below it), never below its measured ms
                    auto eqg = [](double a, double b) { return std::abs(a - b) < 1e-4; };
                    Costs c10; c10.nrLearnedAt[0][0] = true; c10.nrPerMpx[0][0] = 2.0; c10.nrAtMpx[0][0] = 2.0736;              // 1080p 4.1472 ms
                    Costs c4k; c4k.nrLearnedAt[2][0] = true; c4k.nrPerMpx[2][0] = 10.0 / 8.2944; c4k.nrAtMpx[2][0] = 8.2944;     // 4K 10 ms
                    Costs c7; c7.nrLearnedAt[0][0] = true; c7.nrPerMpx[0][0] = 1.5 / 0.9216; c7.nrAtMpx[0][0] = 0.9216;          // 720p 1.5 ms
                    double v1 = 0, v2 = 0, v3 = 0, v4 = 0, v5 = 0;
                    const bool b1 = NrPlanMs(c10, 3.6864, false, v1), b2 = NrPlanMs(c10, 33.1776, false, v2), b3 = NrPlanMs(c4k, 33.1776, false, v3);
                    const bool b4 = NrPlanMs(c7, 3.6864, false, v4), b5 = NrPlanMs(c4k, 2.0736, false, v5);
                    const double k14 = NrSizeScale(3.6864);
                    check(b1 && eqg(v1, 4.1472 * k14) && b2 && eqg(v2, 4.1472 * 12.0) && b3 && eqg(v3, 40.0) && b4 && eqg(v4, 1.5 * k14 / (0.9216 / 2.0736)) &&
                          b5 && eqg(v5, 10.0) && eqg(NrSizeCurve(0.9216), 0.9216 / 2.0736) && eqg(NrSizeCurve(2.0736), 1.0) && eqg(NrSizeCurve(8.2944), 3.0),
                          L"W4g NR learned cross-class scale = the prior's size curve: 1080p -> 1440p x1.578, -> 8K x12; 4K -> 8K x4; 720p -> 1440p by pixels to 1080p then the curve; never below the measured ms",
                          std::format(L"1080p 4.1472 -> 1440p {:.4f} 8K {:.4f} | 4K 10 -> 8K {:.4f} 1080p {:.4f} | 720p 1.5 -> 1440p {:.4f}", v1, v2, v3, v5, v4));
                }
                {   // W4g: mpv native's NR cut hold (pm::NrCutHost, d3d11_backend.cpp): pushcore's cumulative cut count, only increases;
                    // a release is one-shot; NR at 1x (no count) holds until a new file; class back / Auto off end the hold
                    const NrPreset pr = NrPreset::Balanced;
                    NrCutHost h;
                    const int s0 = h.Step(true, pr, 3, false, true);
                    h.FeedCore(3); const int s1 = h.Step(true, pr, 1, false, true); const bool r1 = h.release;
                    h.FeedCore(3); const int s2 = h.Step(true, pr, 1, false, true);
                    h.FeedCore(4); const int s3 = h.Step(true, pr, 1, false, true); const bool t1 = h.TakeRelease(), t2 = h.TakeRelease();
                    const int s4 = h.Step(true, pr, 1, false, false);   // released: stays off whatever runs
                    NrCutHost n; n.FeedCore(5); const int n1 = n.Step(true, pr, 1, false, true);
                    n.FeedCore(0); const int n2 = n.Step(true, pr, 1, false, true);   // a new core starts at 0: no cut
                    n.FeedCore(1); const int n3 = n.Step(true, pr, 1, false, true);   // its first cut
                    NrCutHost x; int xs = x.Step(true, pr, 1, false, true); for (int i = 0; i < 50; ++i) xs = x.Step(true, pr, 1, false, true);
                    NrCutHost y; const int y1 = y.Step(true, pr, 1, false, true), y2 = y.Step(true, pr, 3, false, true);
                    NrCutHost z; const int z1 = z.Step(true, pr, 1, false, true), z2 = z.Step(false, pr, 1, false, true);
                    h.NewFile(); const bool fresh = h.hold.state == 0 && h.cuts == 0 && h.seen == 0 && !h.release;
                    Source hs = low1080; hs.contentClass = 1; hs.nrCut = 1;
                    Source hf = low1080; hf.contentClass = 1; hf.nrCut = 2;
                    const Choice dh = Decide(na, hs, d60, {}, {}), df = Decide(na, hf, d60, {}, {});
                    check(s0 == 0 && s1 == 1 && !r1 && s2 == 1 && s3 == 2 && t1 && !t2 && s4 == 2 && n1 == 1 && n2 == 1 && n3 == 2 && xs == 1 &&
                          y1 == 1 && y2 == 0 && z1 == 1 && z2 == 0 && fresh && dh.nr && !df.nr,
                          L"W4g mpv native NR cut hold: drawn + NR running holds on, the next counted cut switches off (one-shot release); a new core re-bases; no count (1x) holds; class back / Auto off / new file end it",
                          std::format(L"{} {} {} {} rel {}{} {} | new core {} {} {} | 1x {} | back {} {} off {} {} | new file {} | Decide held {} '{}' off {} '{}'", s0, s1, s2, s3, int(t1), int(t2), s4,
                                      n1, n2, n3, xs, y1, y2, z1, z2, int(fresh), int(dh.nr), dh.cleanNote, int(df.nr), df.cleanNote));
                }
                {   // W4h: the VapourSynth route's memo hold (NrMemoAsk / NrMemoStart; the held instance runs NrCutHost)
                    const NrPreset pr = NrPreset::Balanced;
                    bool sp[6] = {};
                    const int a1 = NrMemoAsk(true, true, true, 5, 2, &sp[0]), a2 = NrMemoAsk(true, true, true, 5, -1);
                    const int a3 = NrMemoAsk(true, true, true, 5, 1, &sp[1]), a4 = NrMemoAsk(true, true, true, 5, 0, &sp[2]);
                    const int a5 = NrMemoAsk(true, false, true, 5, 2, &sp[3]), a6 = NrMemoAsk(true, true, false, 5, 2), a7 = NrMemoAsk(false, true, true, 5, 2), a8 = NrMemoAsk(true, true, true, -1, 2);
                    const int m1 = NrMemoStart(1, 5, 5, true, -1), m2 = NrMemoStart(2, 5, 5, true, 0), m3 = NrMemoStart(1, 5, 6, true, -1), m4 = NrMemoStart(1, 5, 5, false, -1);
                    const int m5 = NrMemoStart(1, -1, -1, true, -1), m6 = NrMemoStart(1, 5, 5, true, 0, &sp[4]), m7 = NrMemoStart(1, 5, 5, true, 1, &sp[5]);
                    NrCutHost v; v.FeedCore(7); const int v1 = v.Step(true, pr, 1, false, true);           // first reading = the baseline
                    v.FeedCore(7); const int v2 = v.Step(true, pr, 1, false, true);
                    v.FeedCore(8); const int v3 = v.Step(true, pr, 1, false, true); const bool r1 = v.TakeRelease(), r2 = v.TakeRelease();
                    const int v4 = v.Step(true, pr, 1, false, false);
                    NrCutHost u; int us = 0; for (int i = 0; i < 60; ++i) us = u.Step(true, pr, 1, false, true);   // 1x: no cut count
                    Source vh = low1080; vh.contentClass = 1; vh.nrCut = m1;
                    Source vn = low1080; vn.contentClass = 1; vn.nrCut = m3;
                    const Choice dh = Decide(na, vh, d60, {}, {}), dn = Decide(na, vn, d60, {}, {});
                    check(a1 == 1 && !sp[0] && a2 == 1 && a3 == 0 && sp[1] && a4 == 0 && sp[2] && a5 == 0 && !sp[3] && a6 == 0 && a7 == 0 && a8 == 0 &&
                          m1 == 1 && m2 == 2 && m3 == 0 && m4 == 0 && m5 == 0 && m6 == 0 && sp[4] && m7 == 1 && !sp[5] &&
                          v1 == 1 && v2 == 1 && v3 == 2 && r1 && !r2 && v4 == 2 && us == 1 && dh.nr && !dn.nr,
                          L"W4h VS NR memo hold: asked with 2 re-adds left (else the mid-shot switch-off, spent); kept for the same known file + NR Auto, a new file resets, no re-add left drops it; release at the first cut once; 1x holds",
                          std::format(L"ask {} {} spent {} {} {}{} | no NR {} not off {} Auto off {} no file {} | start {} {} new file {} off {} no file {} left0 {}{} left1 {} | cut {} {} {} rel {}{} {} | 1x {} | Decide same file {} new file {}",
                                      a1, a2, a3, a4, int(sp[1]), int(sp[2]), a5, a6, a7, a8, m1, m2, m3, m4, m5, m6, int(sp[4]), m7, v1, v2, v3, int(r1), int(r2), v4, us, int(dh.nr), int(dn.nr)));
                }
                // W4c: the learned NR cost by work size + temporal flag (NrWorkMpx / NrPlanMs), exact known answers
                Costs leg; leg.learnedNr = true; leg.nrMs = 3.992;                         // the old key alone (this PC's value)
                Costs same; same.nrLearnedAt[2][1] = true; same.nrPerMpx[2][1] = 2.5;      // 4K temporal-on measured
                Costs off1; off1.nrLearnedAt[0][0] = true; off1.nrPerMpx[0][0] = 2.0;      // 1080p temporal-off only
                Costs off4; off4.nrLearnedAt[2][0] = true; off4.nrPerMpx[2][0] = 2.0;      // 4K temporal-off only
                Costs both = leg; both.nrLearnedAt[0][0] = true; both.nrPerMpx[0][0] = 1.0; // the new slot wins over the old key
                double m1 = 0, m2 = 0, m3 = 0, m4 = 0, m5 = 0, m6 = 0; bool none = true;
                const bool k1 = NrPlanMs(same, 8.2944, true, m1), k2 = NrPlanMs(off1, 8.2944, true, m2), k3 = NrPlanMs(off4, NrWorkMpx(1280, 720, kNrSizeRealtime), false, m3);
                const bool k4 = NrPlanMs(same, 2.0736, false, m4), k5 = NrPlanMs(both, 2.0736, false, m5), k6 = NrPlanMs(leg, 2.0736, true, m6);
                { double z = 0; none = !NrPlanMs(Costs{}, 8.2944, true, z); }
                const Choice g4 = Decide(na, low4k, d4k, leg, {}), gc = Decide(nc, low4k, d4k, leg, {}), go = Decide(na, low4k, d4k, leg, gOld);
                auto eq = [](double a, double b) { return std::abs(a - b) < 1e-6; };
                check(eq(NrWorkMpx(3840, 2160, kNrSizeRealtime), 2.0736) && eq(NrWorkMpx(3840, 2160, kNrSizeNative), 8.2944) && eq(NrWorkMpx(1280, 720, kNrSizeRealtime), 0.9216) &&
                      eq(NrWorkMpx(2560, 1080, kNrSizeRealtime), 1920.0 * 810 / 1e6) && NrCostClass(8.2944) == 2 && NrCostClass(0.9216) == 0 && NrCostClass(3.6864) == 1 &&
                      k1 && eq(m1, 20.736) && k2 && eq(m2, 4.1472 * 3.0) && k3 && eq(m3, 16.5888) && k4 && eq(m4, 2.5 * 8.2944) && k5 && eq(m5, 2.0736) && k6 && eq(m6, 3.992) && none &&
                      g4.nr && eq(g4.nrCountedMs, std::max(3.992, Costs{}.nrMs) * 3.0) && gc.nr && eq(gc.nrCountedMs, std::max(3.992, Costs{}.nrMs)) && go.nr && eq(go.nrCountedMs, std::max(3.992, Costs{}.nrMs)) &&
                      NrCostSlotName(2, true) == L"NrMpx-2160-t1" && NrCostSlotName(0, false) == L"NrMpx-1080-t0",
                      L"W4c NR learned cost by work size + temporal: same class per Mpx (at / above the class size), another class by the size curve (W4g) never below it, temporal-off stands in for on (not modelled), old NrMs = 1080p temporal-off",
                      std::format(L"same {:.4f} 1080->4K {:.4f} 4K->720p {:.4f} t1->t0 {:.4f} new>old {:.4f} old t1 {:.4f} | plan 4K preset {:.4f} custom {:.4f} old core {:.4f} (x{} {:.2f}/{:.2f} ms)",
                                  m1, m2, m3, m4, m5, m6, g4.nrCountedMs, gc.nrCountedMs, go.nrCountedMs, g4.multiplier, g4.predictedMs, g4.budgetMs));
                // W4d: the same-class branch never plans below the class (old NrMs never below itself; HEAD 58bac9e counted a 720p
                // plan at 1.774 ms from NrMs 3.992). A new slot measured below its class size plans ABOVE its measurement (known over-count)
                double f1 = 0, f2 = 0, f3 = 0;
                Costs sub; sub.nrLearnedAt[0][0] = true; sub.nrPerMpx[0][0] = 1.5 / 0.9216;   // a 720p graph measured at 1.5 ms
                const bool q1 = NrPlanMs(leg, 0.9216, false, f1), q2 = NrPlanMs(off1, 0.9216, false, f2), q3 = NrPlanMs(sub, 0.9216, false, f3);
                Settings ncOff = nc; ncOff.sharper = kOff;   // W4f: 720p-size plans (no SR: NR works on the source)
                const Choice h7 = Decide(naOff, s720, d60, leg, {}), hc = Decide(ncOff, s720, d60, leg, {});
                check(q1 && eq(f1, 3.992) && q2 && eq(f2, 2.0 * 2.0736) && q3 && eq(f3, 1.5 / 0.9216 * 2.0736) && h7.nr && eq(h7.nrCountedMs, std::max(3.992, Costs{}.nrMs)) && hc.nr && eq(hc.nrCountedMs, std::max(3.992, Costs{}.nrMs)),
                      L"W4d NR learned cost floor: a plan below its class size never counts below the class (old NrMs 3.992 at 720p = 3.992); a 720p-measured value WITHOUT a stored size (older key) over-counts x2.25 (W4e stores the size)",
                      std::format(L"old 720p {:.4f} new 1080p-slot at 720p {:.4f} 720p-measured 1.5 ms plans {:.4f} | Decide 720p preset {:.4f} custom {:.4f}", f1, f2, f3, h7.nrCountedMs, hc.nrCountedMs));
                // W4d: the 8 NrMpx slots round-trip through the store (pure Values map): at / below the prior per Mpx trusted at once,
                // above it untrusted after one session (plain value removed, history kept)
                {
                    learned::Values v; learned::Reset(v, L"gpu");
                    const uint32_t s1 = learned::BeginSession(v);
                    Costs c1; learned::LoadCosts(v, s1, c1);
                    learned::SaveSession(v, s1, { { L"NrMpx-2160-t1", 1.5 }, { L"NrMpx-1080-t0", 1.2 }, { L"NrMpx-1440-t0", 3.0 } }, c1);
                    const uint32_t s2 = learned::BeginSession(v);
                    Costs c2; learned::LoadCosts(v, s2, c2);
                    int named = 0;
                    for (auto& sl : learned::Slots(c2)) if (sl.name.rfind(L"NrMpx-", 0) == 0) ++named;
                    bool all = true;
                    for (int i = 0; i < kNrCostClasses; ++i)
                        for (int t = 0; t < 2; ++t) {
                            int k = 0; for (auto& sl : learned::Slots(c2)) if (sl.name == NrCostSlotName(i, t != 0)) ++k;
                            all = all && k == 1;
                        }
                    check(named == 8 && all && c2.nrLearnedAt[2][1] && eq(c2.nrPerMpx[2][1], 1.5) && c2.nrLearnedAt[0][0] && eq(c2.nrPerMpx[0][0], 1.2) && !c2.nrLearnedAt[1][0] &&
                          learned::Get(v, L"NrMpx-2160-t1") == L"1.5000" && learned::Get(v, L"NrMpx-1440-t0").empty() && !learned::Get(v, L"NrMpx-1440-t0.h").empty(),
                          L"W4d store: the NrMpx-<h>-t<0|1> slots round-trip (SaveSession -> LoadCosts); above the prior per Mpx untrusted after one session",
                          std::format(L"slots {} each once {} | 2160-t1 {} {:.4f} 1080-t0 {} {:.4f} 1440-t0 learned {} plain '{}' h '{}'", named, int(all), int(c2.nrLearnedAt[2][1]), c2.nrPerMpx[2][1],
                                      int(c2.nrLearnedAt[0][0]), c2.nrPerMpx[0][0], int(c2.nrLearnedAt[1][0]), learned::Get(v, L"NrMpx-1440-t0"), learned::Get(v, L"NrMpx-1440-t0.h")));
                }
                // W4e: the learned NR value keeps its measured work size (nrAtMpx): plan = per Mpx x the plan's size, never below the
                // measured ms; a value without a stored size (an older key) keeps the W4d class floor
                {
                    double e1 = 0, e2 = 0, e3 = 0, e4 = 0, e5 = 0, e6 = 0;
                    Costs at7; at7.nrLearnedAt[0][0] = true; at7.nrPerMpx[0][0] = 1.5 / 0.9216; at7.nrAtMpx[0][0] = 0.9216;   // 720p measured 1.5 ms
                    const bool r1 = NrPlanMs(at7, 0.9216, false, e1), r2 = NrPlanMs(at7, 2.0736, false, e2), r3 = NrPlanMs(at7, NrWorkMpx(854, 480, kNrSizeRealtime), false, e3);
                    const bool r4 = NrPlanMs(at7, 8.2944, false, e4), r5 = NrPlanMs(sub, 0.9216, false, e5), r6 = NrPlanMs(leg, 0.9216, false, e6);
                    check(r1 && eq(e1, 1.5) && r2 && eq(e2, 3.375) && r3 && eq(e3, 1.5) && r4 && eq(e4, 10.125) && r5 && eq(e5, 3.375) && r6 && eq(e6, 3.992),
                          L"W4e NR measured size: a value kept with its measured work size plans per Mpx x the plan's size, never below its measured ms (720p 1.5 ms -> 720p 1.5, 1080p 3.375); no stored size = the W4d class floor",
                          std::format(L"720p {:.4f} 1080p {:.4f} 480p {:.4f} 4K {:.4f} | no size 720p {:.4f} old NrMs 720p {:.4f}", e1, e2, e3, e4, e5, e6));
                }
                // W4e: the size round-trips through the store, paired by session with the value Resolve picks (not the lowest size);
                // an older key (value history only) loads without a size
                {
                    auto close3 = [](double a, double b) { return std::abs(a - b) < 1e-3; };
                    learned::Values v; learned::Reset(v, L"gpu");
                    const uint32_t s1 = learned::BeginSession(v);
                    Costs c1; learned::LoadCosts(v, s1, c1);
                    learned::SaveSession(v, s1, { { L"NrMpx-1080-t0", 1.5 / 0.9216 }, { L"NrAtMpx-1080-t0", 0.9216 } }, c1);
                    const uint32_t s2 = learned::BeginSession(v);
                    Costs c2; const int n2 = learned::LoadCosts(v, s2, c2);
                    double p2 = 0; const bool b2 = NrPlanMs(c2, 0.9216, false, p2);
                    const std::wstring plain2 = learned::Get(v, L"NrAtMpx-1080-t0");
                    learned::SaveSession(v, s2, { { L"NrMpx-1080-t0", 1.0 }, { L"NrAtMpx-1080-t0", 2.0736 } }, c2);
                    const uint32_t s3 = learned::BeginSession(v);
                    Costs c3; learned::LoadCosts(v, s3, c3);
                    learned::Values o; learned::Reset(o, L"gpu");
                    const uint32_t o1 = learned::BeginSession(o);
                    o[L"NrMpx-1080-t0.h"] = std::format(L"{}:1.6276", o1);
                    const uint32_t o2 = learned::BeginSession(o);
                    Costs co; learned::LoadCosts(o, o2, co);
                    double po = 0; const bool bo = NrPlanMs(co, 0.9216, false, po);
                    check(n2 == 1 && c2.nrLearnedAt[0][0] && eq(c2.nrAtMpx[0][0], 0.9216) && plain2 == L"0.9216" && b2 && close3(p2, 1.5) &&
                          c3.nrLearnedAt[0][0] && eq(c3.nrPerMpx[0][0], 1.0) && eq(c3.nrAtMpx[0][0], 2.0736) && learned::Get(v, L"NrAtMpx-1080-t0") == L"2.0736" &&
                          co.nrLearnedAt[0][0] && co.nrAtMpx[0][0] == 0 && bo && close3(po, 3.375) && learned::Get(o, L"NrAtMpx-1080-t0").empty(),
                          L"W4e store pair: the measured size round-trips with its value (same session as the value picked, not the lowest size); an older key loads with no size (class floor)",
                          std::format(L"s2 trusted {} at {:.4f} plain '{}' plan 720p {:.4f} | s3 {:.4f} at {:.4f} plain '{}' h '{}' | old key at {:.4f} plan 720p {:.4f}", n2, c2.nrAtMpx[0][0], plain2, p2,
                                      c3.nrPerMpx[0][0], c3.nrAtMpx[0][0], learned::Get(v, L"NrAtMpx-1080-t0"), learned::Get(v, L"NrAtMpx-1080-t0.h"), co.nrAtMpx[0][0], po));
                }
            }
            {   // W3b: NR Auto x 4 presets x measured classes {0, 1, 1+CG, 2, 3, 4} through Decide: on / nrAuto / dials / note;
                // hand-drawn (1, not CG) only for Maximum; the pinned Animation setting (Off / On) never changes it
                bool ok = true; std::wstring bad;
                struct K { int c; bool cg; };
                for (NrPreset p : { NrPreset::Subtle, NrPreset::Balanced, NrPreset::Transformative, NrPreset::Maximum })
                    for (K k : { K{ 0, false }, K{ 1, false }, K{ 1, true }, K{ 2, false }, K{ 3, false }, K{ 4, false } }) {
                        Source sc = low1080; sc.contentClass = k.c; sc.contentCg = k.cg; sc.contentConf = k.c ? 0.9f : 0.0f;
                        const bool want = !(k.c == 1 && !k.cg && p != NrPreset::Maximum);
                        const NrAutoChoice pick = NrAutoPick(p, k.c, k.cg);
                        const std::wstring note = want ? std::format(L"on, {} ({})", NrPresetStr(p), pick.why) : std::format(L"off, {}: {}", NrPresetStr(p), pick.why);
                        for (int anim : { kAuto, kOff, 1 }) {
                            Settings sa; sa.cleanUp = kNrAuto; sa.nrPreset = p; sa.animation = anim;
                            const Choice c = Decide(sa, sc, d60, {}, {});
                            PushCoreSettings cs{}; cs.structSize = sizeof(cs); cs.nr = c.nr ? 1 : 0; pm::NrFillCore(cs, c.nrAuto, c.nrDials, true);
                            const NrDials d = NrPresetDials(p);
                            const bool fillOk = want ? (cs.extMask & PUSHCORE_EXT_NR_DIALS) && cs.nrIntensity == d.intensity && cs.nrTone == d.tone &&
                                                       cs.nrStructure == d.structure && cs.nrSkin == d.skin && cs.nrResidualTotal == d.residual &&
                                                       cs.nrSize == uint32_t(d.size) && cs.nrTemporal == (d.temporal ? 1u : 0u)
                                                     : cs.extMask == 0;
                            const bool one = c.nr == want && c.nrAuto == want && (!want || c.nrDials == d) && c.cleanNote == note && fillOk;
                            if (!one && bad.empty()) bad = std::format(L"{} class {}{} anim {}: nr {} note '{}'", NrPresetStr(p), k.c, k.cg ? L"+CG" : L"", anim, int(c.nr), c.cleanNote);
                            ok = ok && one;
                        }
                    }
                check(ok, L"NR Auto: 4 presets x 6 measured classes x 3 Animation pins -> on/off, dials, note, pushcore fill", bad);
            }
            fails += W3cCutHoldRows(low1080, d60);   // its own frame (main's stack is near its limit)
        }
        wprintf(L"  vendor paths: %d failed\n", fails);
    }
    // ---- G10 Intel methods: XeSS FG / XeSS SR / Intel VSR / VPL FI in Auto, pushcore's numbering of them
    wprintf(L"\n[intel video] G10\n");
    {
        int fails = 0;
        auto check = [&](bool ok, const wchar_t* what, const std::wstring& detail = L"") { wprintf(L"  %-74ls [%ls]%ls%ls\n", what, ok ? L"PASS" : L"FAIL", detail.empty() ? L"" : L"  ", detail.c_str()); fails += ok ? 0 : 1; };
        const Source film{ 1920, 1080, 23.976, false, 0.5 };
        Costs cold; cold.card = 6.0;
        Gpu arc = Family(kIntel, L"Intel(R) Arc(TM) B580 Graphics"); arc.available |= 1u << kCapXefg;
        const Choice x1 = Decide({}, film, d60, cold, arc);
        check(x1.fgMethod == FgMethod::XeFg && x1.multiplier >= 2, L"Arc with XeSS FG (self-test passed): XeSS FG first", x1.smootherNote + L" | " + x1.stoppedAt);
        const Choice x2 = Decide({}, film, d60, cold, Family(kIntel, L"Intel(R) Arc(TM) B580 Graphics"));
        check(x2.fgMethod != FgMethod::XeFg && x2.fgMethod != FgMethod::Vpl, L"Arc without the Intel capabilities: never XeSS FG / VPL", x2.smootherNote);
        Gpu arcSr = arc; arcSr.available |= 1u << kCapXessSr; arcSr.reason[kCapXessSr] = L"ms4k=2.50"; ReadMeasured(arcSr);
        const Display d4k{ L"4K 60", 60.0, 3840, 2160, false };
        const Choice x3 = Decide({}, film, d4k, cold, arcSr);
        check(arcSr.xessMs4k > 2.4 && arcSr.xessMs4k < 2.6 && x3.sr && x3.srMethod == Upscaler::Xess,
              L"Arc with XeSS SR, 4K screen: XeSS SR (measured ms4k read from the capability)", x3.sharperNote);
        check(CoreFgFor(FgMethod::XeFg) == 6u && CoreFgFor(FgMethod::Vpl) == 7u && CoreSrMethod(Upscaler::Xess) == 3u && CoreSrMethod(Upscaler::IntelVsr) == 4u
              && UpscalerOfCore(3) == Upscaler::Xess && UpscalerOfCore(4) == Upscaler::IntelVsr, L"XeSS FG 6, VPL 7, XeSS SR 3, Intel VSR 4 (PUSHCORE_FG_* / SR_METHOD_*)");
        Gpu vplArc = Family(kIntel, L"Intel(R) Arc(TM) A770 Graphics"); vplArc.available |= 1u << kCapVplFi; vplArc.reason[kCapVplFi] = L"gate passed ms=9.50 psnr=31.0 maxM=4";
        ReadMeasured(vplArc);
        check(vplArc.vplGate && vplArc.vplMs1080 > 9.4 && vplArc.vplMs1080 < 9.6 && FgOrder(vplArc).front() == FgMethod::Vpl, L"VPL's gate and cost read from the capability; VPL first once gated");
        // XeSS on the GPUs without a better method (GTX, RX 5000, other): a measured candidate; never on RTX / RX 6000+
        {
            Gpu gtx = Family(kGtx, L"NVIDIA GeForce GTX 1080"); gtx.available |= (1u << kCapXefg) | (1u << kCapXessSr);
            gtx.reason[kCapXefg] = L"ms4k=6.00"; gtx.reason[kCapXessSr] = L"ms4k=3.00"; ReadMeasured(gtx);
            Costs slowPfGtx = cold; slowPfGtx.pfBenched = true; for (int t = 0; t < 3; ++t) { slowPfGtx.pfFirst[t] = 60 + 20 * t; slowPfGtx.pfNext[t] = 50 + 20 * t; }
            ApplyMeasuredCard(slowPfGtx);
            const Choice g1 = Decide({}, film, d60, slowPfGtx, gtx);
            check(gtx.xefgMs4k > 5.9 && g1.fgMethod == FgMethod::XeFg && g1.multiplier >= 2, L"GTX 1080, PushFlow measured too slow: XeSS FG (measured) before NVOF / FSR FG", g1.smootherNote + L" | " + g1.stoppedAt);
            const Display d4k{ L"4K 60", 60.0, 3840, 2160, false };
            const Choice g2 = Decide({}, film, d4k, slowPfGtx, gtx);
            check(g2.sr && g2.srMethod == Upscaler::Xess, L"GTX 1080, 4K screen: XeSS SR (DP4a, measured) over FSR", g2.sharperNote);
            Gpu rx5 = Family(kRdna1, L"AMD Radeon RX 5700 XT"); rx5.available |= 1u << kCapXefg;
            check(FgOrder(rx5)[1] == FgMethod::XeFg && FgOrder(Family(kOtherGpu, L"x"))[1] == FgMethod::XeFg, L"RX 5000 and other GPUs: XeSS FG right after PushFlow");
            {   // P639: DirectML VFG (kCapVfg off NVIDIA = self-test pending or passed) right before PushFlow, at most 8x; NVIDIA unchanged
                bool ok = true, sens = true;
                for (uint32_t f : { kRdna4, kRdna3, kRdna2, kRdna1, kAmdOther, kIntel, kOtherGpu }) {
                    Gpu off = Family(f, L"x"); Gpu on = off; on.available |= 1u << kCapVfg;
                    std::vector<FgMethod> o = FgOrder(on), base = FgOrder(off);
                    const auto v = std::find(o.begin(), o.end(), FgMethod::Vfg);
                    ok = ok && v != o.end() && v + 1 != o.end() && v[1] == FgMethod::PushFlow && std::erase(o, FgMethod::Vfg) == 1 && o == base;
                    sens = sens && std::find(base.begin(), base.end(), FgMethod::Vfg) == base.end() && MaxMultiplier(FgMethod::Vfg, on) == 8;
                }
                check(ok, L"DirectML VFG: AMD / Intel / other with the capability: VFG right before PushFlow, the rest unchanged");
                check(sens, L"DirectML VFG: without the capability no VFG rung (sensitivity arm); at most 8x off NVIDIA");
                bool nv = true;
                for (uint32_t f : { kRtx50, kRtx40, kRtx30 }) { Gpu a = Family(f, L"x"), b = a; b.available |= 1u << kCapVfg; nv = nv && FgOrder(a) == FgOrderFamily(a) && FgOrder(b) == FgOrderFamily(b) && b.nativeVfg() && !DmlVfg(FgMethod::Vfg, b); }
                check(nv && MaxMultiplier(FgMethod::Vfg, Family(kRtx50, L"x")) == VfgCeiling() && VfgCeiling() > 8, L"DirectML VFG: RTX 30 / 40 / 50 orders and native VFG ceiling unchanged (above 8x, sensitivity arm)");
                {   // P832: RTX 20 and GTX (no native VFG) with the capability: DirectML VFG right after DLSS-G, before PushFlow; 8x; q 1..2; label
                    bool nn = true;
                    for (uint32_t f : { kRtx20, kGtx }) {
                        Gpu a = Family(f, L"x"), b = a; b.available |= 1u << kCapVfg;
                        std::vector<FgMethod> o = FgOrder(b); const std::vector<FgMethod> base = FgOrder(a);
                        const auto v = std::find(o.begin(), o.end(), FgMethod::Vfg);
                        nn = nn && !b.nativeVfg() && b.nvidia() && v != o.end() && v != o.begin() && v[-1] == FgMethod::Dlssg && v + 1 != o.end() && v[1] == FgMethod::PushFlow
                             && std::erase(o, FgMethod::Vfg) == 1 && o == base && std::find(base.begin(), base.end(), FgMethod::Vfg) == base.end()
                             && MaxMultiplier(FgMethod::Vfg, b) == 8 && DmlVfg(FgMethod::Vfg, b) && RunQuality(FgMethod::Vfg, 0, b) == 1 && RunQuality(FgMethod::Vfg, 5, b) == 2
                             && std::wstring(FgMethodLabel(FgMethod::Vfg, b)) == L"DirectML VFG (Experimental)";
                    }
                    check(nn, L"DirectML VFG (P832): RTX 20 / GTX with the capability: VFG right after DLSS-G, before PushFlow, 8x, quality 1..2, DirectML label; none without it");
                    // P832 blind spot: RTX 20 with DLSS-G, RTX VSR and DirectML VFG: Prefer visuals keeps the DLSS-G pick and RTX VSR's level
                    Gpu r0 = Family(kRtx20, L"NVIDIA GeForce RTX 2080 Ti"); r0.available |= (1u << kCapDlssg) | (1u << kCapRtxVsr); r0.reason[kCapRtxVsr].clear();
                    Gpu r1 = r0; r1.available |= 1u << kCapVfg;
                    const Choice c0 = Decide({}, film, d144, cold, r0), c1 = Decide({}, film, d144, cold, r1);
                    check(c0.fgMethod == FgMethod::Dlssg && c0.multiplier >= 2 && c1.fgMethod == c0.fgMethod && c1.multiplier == c0.multiplier && c1.srLevel == c0.srLevel && c1.sr == c0.sr,
                          L"DirectML VFG (P832): RTX 20 DLSS-G pick and RTX VSR level kept with VFG on",
                          std::format(L"(off {} {}x L{}, on {} {}x L{}) {} | {}", FgMethodLabel(c0.fgMethod), c0.multiplier, c0.srLevel, FgMethodLabel(c1.fgMethod), c1.multiplier, c1.srLevel, c0.smootherNote, c1.smootherNote));
                    // P837: the guard's own row. Without it the Prefer visuals VFG block runs on the DLSS-G pick (DLSS-G stays first in
                    // the order, so VFG never becomes the pick there) and reverts with "VFG ... cannot reach 2x at any RTX VSR level" in
                    // the stop note; with it the plan and its note are the VFG-off ones. Also with a fast VFG cost (VFG would fit at 2x)
                    Costs fastVfg = cold; for (auto& v : fastVfg.vfgMedium) v = 0.01; for (auto& v : fastVfg.vfgHigh) v = 0.01;
                    bool gd = c1.stoppedAt == c0.stoppedAt && c1.qualityNote == c0.qualityNote;
                    const Choice f0 = Decide({}, film, d144, fastVfg, r0), f1 = Decide({}, film, d144, fastVfg, r1);
                    gd = gd && f0.fgMethod == FgMethod::Dlssg && f0.multiplier >= 2 && f1.fgMethod == f0.fgMethod && f1.multiplier == f0.multiplier && f1.srLevel == f0.srLevel && f1.stoppedAt == f0.stoppedAt;
                    check(gd, L"DirectML VFG (P837): RTX 20 Prefer visuals with a DLSS-G 2x+ pick: VFG on leaves the plan and its stop note as with VFG off (guard row)",
                          std::format(L"off: {} | on: {} | fast VFG on: {} {}x | {}", c0.stoppedAt, c1.stoppedAt, FgMethodLabel(f1.fgMethod), f1.multiplier, f1.stoppedAt));
                  {   // P837 (item 4, pick b): RX 9000 with FSR 4 FG: FSR 4 FG at 2x unless an earlier method reaches a higher multiplier.
                    // The arm without kCapFsr4Fg is the old pick (the capability only changes the label elsewhere: sensitivity arm)
                    int nI = 0, nII = 0, nIII = 0, nV = 0, nPin = 0; bool okR = true, okOther = true, okPin = true;
                    std::wstring bad;
                    const Display dRows[] = { d60, d144, d120, d4k };
                    for (const Display& dd : dRows) for (double card : { 0.5, 1.0, 2.0, 4.0, 8.0, 16.0, 32.0 }) for (int big = 0; big < 2; ++big) for (int vfgCap = 0; vfgCap < 2; ++vfgCap) {
                        const Source sp{ big ? 3840u : 1920u, big ? 2160u : 1080u, 23.976, false, 0.5 };
                        Costs cc; cc.card = card;
                        Gpu on = Family(kRdna4, L"AMD Radeon RX 9070 XT"); if (vfgCap) on.available |= 1u << kCapVfg;
                        Gpu off = on; off.available &= ~(1u << kCapFsr4Fg);
                        for (int pre = 0; pre < 2; ++pre) {
                            const Settings st = pre ? Ladder() : Settings{};
                            const Choice a = Decide(st, sp, dd, cc, on), o = Decide(st, sp, dd, cc, off);
                            Settings fo = st; fo.fgMethod = FgMethod::Fsr;   // what FSR alone reaches here
                            const Choice fs = Decide(fo, sp, dd, cc, off);
                            const bool fsr2 = fs.fgMethod == FgMethod::Fsr && fs.multiplier >= 2;
                            bool row = true;
                            if (o.multiplier > 2) { row = a.fgMethod == o.fgMethod && a.multiplier == o.multiplier; if (row && o.fgMethod != FgMethod::Fsr) ++nII; }   // (ii)
                            else if (o.fgMethod == FgMethod::Vfg && o.multiplier == 2) {   // (v) P841: a VFG 2x pick (DirectML VFG / VFG-EMA) stays VFG
                                row = a.fgMethod == o.fgMethod && a.multiplier == o.multiplier && a.srLevel == o.srLevel;
                                if (row && fsr2) ++nV;   // counted only where FSR alone reaches 2x (where the give-way could act)
                            }
                            else if (fsr2) {   // (i) / (iii): FSR 4 FG at 2x
                                row = a.fgMethod == FgMethod::Fsr && a.multiplier == 2;
                                if (row && o.fgMethod != FgMethod::Fsr) { if (dd.refreshHz < 3 * 23.976) ++nI; else ++nIII; }
                            } else row = a.fgMethod == o.fgMethod && a.multiplier == o.multiplier;
                            if (!row && bad.empty()) bad = std::format(L"{:.0f} Hz card {} {} vfg {} {}: now {} {}x, old {} {}x, FSR alone {} {}x | {}", dd.refreshHz, card, big ? L"2160p" : L"1080p", vfgCap,
                                                                      pre ? L"smoothness" : L"visuals", FgMethodLabel(a.fgMethod, on), a.multiplier, FgMethodLabel(o.fgMethod, off), o.multiplier,
                                                                      FgMethodLabel(fs.fgMethod, off), fs.multiplier, a.stoppedAt);
                            okR = okR && row;
                            // a pinned multiplier (3x) or a pinned method never becomes FSR 4 FG at 2x
                            Settings p3 = st; p3.smoother = 3; Settings pmeth = st; pmeth.fgMethod = FgMethod::PushFlow;
                            const Choice ap = Decide(p3, sp, dd, cc, on), op = Decide(p3, sp, dd, cc, off), am = Decide(pmeth, sp, dd, cc, on), om = Decide(pmeth, sp, dd, cc, off);
                            const bool pinRow = ap.fgMethod == op.fgMethod && ap.multiplier == op.multiplier && !(ap.fgMethod == FgMethod::Fsr && ap.multiplier == 2 && op.multiplier >= 3)
                                                && am.fgMethod == om.fgMethod && am.multiplier == om.multiplier;
                            okPin = okPin && pinRow; if (pinRow && op.multiplier >= 3) ++nPin;
                        }
                        // (iv) other families: the capability (forced on) changes nothing
                        for (uint32_t f : { kRdna3, kRdna2, kIntel, kRtx50 }) {
                            Gpu g0 = Family(f, L"x"), g1 = g0; g1.available |= 1u << kCapFsr4Fg;
                            const Choice b0 = Decide({}, sp, dd, cc, g0), b1 = Decide({}, sp, dd, cc, g1);
                            okOther = okOther && b0.fgMethod == b1.fgMethod && b0.multiplier == b1.multiplier && b0.stoppedAt == b1.stoppedAt;
                        }
                    }
                    check(okR && nI > 0, L"RX 9000 FSR 4 FG first (P837): (i) where 2x is the most the display takes, FSR 4 FG 2x instead of the old 2x pick", std::format(L"{} rows; {}", nI, bad));
                    check(okR && nII > 0, L"RX 9000 FSR 4 FG first (P837): (ii) a method reaching 3x+ keeps its pick", std::format(L"{} rows", nII));
                    check(okR && nIII > 0, L"RX 9000 FSR 4 FG first (P837): (iii) a 3x+ display where nothing reaches above 2x: FSR 4 FG 2x", std::format(L"{} rows", nIII));
                    check(okOther, L"RX 9000 FSR 4 FG first (P837): (iv) RX 7000 / RX 6000 / Intel / RTX 50 unchanged with the capability forced on");
                    check(okR && nV > 0, L"RX 9000 FSR 4 FG first (P841): (v) a VFG 2x pick (DirectML VFG / VFG-EMA) stays VFG; the fidelity re-measure decides FSR 4 FG vs VFG",
                          std::format(L"{} rows; (i) {} (iii) {}; {}", nV, nI, nIII, bad));
                    check(okPin && nPin > 0, L"RX 9000 FSR 4 FG first (P837): a pinned 3x or a pinned method is never turned into FSR 4 FG at 2x", std::format(L"{} pinned 3x+ rows", nPin));
                  }
                    // the pushcore decision (dmlvfg_caps.h): NVIDIA RTX 20 / GTX route (allow-list), RTX 30 / 40 / 50 refused, AMD unchanged
                    namespace dv = pushmpc::dmlvfg;
                    const dv::Files all{ true, true, true, true };
                    bool dr = true;
                    for (uint32_t fam : { 4u, 5u }) { const dv::Decision d = dv::Decide(0x10DE, false, all, false, true, !dv::NvidiaNoNativeVfg(0x10DE, fam)); dr = dr && d.route && d.hardware && d.available; }
                    for (uint32_t fam : { 0u, 1u, 2u, 3u }) { const dv::Decision d = dv::Decide(0x10DE, false, all, false, true, !dv::NvidiaNoNativeVfg(0x10DE, fam)); dr = dr && !d.route && !d.hardware && !d.available; }
                    dr = dr && dv::Decide(0x1002, false, all, false, true, false).available && !dv::NvidiaNoNativeVfg(0x1002, 4u) && !dv::Decide(0x10DE, true, all, false, true, false).route;
                    check(dr, L"DirectML VFG (P832): pushcore decision: NVIDIA RTX 20 / GTX route, RTX 30 / 40 / 50 and unknown NVIDIA refused, AMD routes, software refused");
                }
                bool m8 = true;   // what Auto decides with the capability on / off (findings: the cost prior off NVIDIA is NVIDIA's)
                for (uint32_t f : { kRdna4, kRdna2, kIntel }) for (int cap = 0; cap < 2; ++cap) {
                    Gpu gg = Family(f, f == kRdna4 ? L"AMD Radeon RX 9070 XT" : f == kRdna2 ? L"AMD Radeon RX 6600" : L"Intel Arc B580");
                    if (cap) gg.available |= 1u << kCapVfg;
                    const Choice a = Decide({}, film, d4k, cold, gg);
                    m8 = m8 && !(a.fgMethod == FgMethod::Vfg && a.multiplier > 8);
                    wprintf(L"  DirectML VFG finding: %ls cap %d -> %ls %dx q%d sr %d level %d\n", gg.name.c_str(), cap, FgMethodLabel(a.fgMethod), a.multiplier, a.fgQuality, a.sr, a.srLevel);
                }
                check(m8, L"DirectML VFG: Auto never decides above 8x off NVIDIA");
                // P654 probe: 120 / 240 Hz 4K SDR, 1080p and 4K sources, the card's own cold prior (name table) and x2 (print-only arm)
                bool p1 = true, p2 = true, p3 = true, q12 = true; int smVfg = 0;
                for (int sm = 0; sm < 2; ++sm) for (uint32_t f : { kRdna4, kRdna2, kIntel }) for (double hz : { 120.0, 240.0 }) for (int big = 0; big < 2; ++big) for (int k2 = 0; k2 < 2; ++k2) for (int cap = 0; cap < 2; ++cap) {
                    Gpu gg = Family(f, f == kRdna4 ? L"AMD Radeon RX 9070 XT" : f == kRdna2 ? L"AMD Radeon RX 6600" : L"Intel Arc B580");
                    if (cap) gg.available |= 1u << kCapVfg;
                    Costs cc; cc.card = CardFactor(gg.name, gg.family) * (k2 ? 2.0 : 1.0);
                    const Display dh{ hz == 120.0 ? L"4K 120" : L"4K 240", hz, 3840, 2160, false };
                    const Source sp{ big ? 3840u : 1920u, big ? 2160u : 1080u, 23.976, false, 0.5 };
                    const Choice a = Decide(sm ? Ladder() : Settings{}, sp, dh, cc, gg);
                    const bool vfg = a.fgMethod == FgMethod::Vfg && a.multiplier >= 2;
                    if (!k2) { p1 = p1 && !(vfg && a.multiplier > 8); p2 = p2 && !(vfg && !cap); p3 = p3 && !(a.multiplier >= 2 && a.predictedMs > a.budgetMs + 1e-6); }
                    q12 = q12 && !(vfg && (a.fgQuality < 1 || a.fgQuality > 2)); if (vfg && sm) ++smVfg;
                    wprintf(L"  DirectML VFG probe: %ls %ls card %.1f %.0f Hz %ls cap %d -> %ls %dx q%d, predicted %.1f of %.1f ms, VFG prior at this m/q %.1f ms | %ls\n",
                            sm ? L"smoothness" : L"visuals", gg.name.c_str(), cc.card, hz, big ? L"2160p" : L"1080p", cap, a.multiplier >= 2 ? FgMethodLabel(a.fgMethod, gg) : L"off", a.multiplier, a.fgQuality, a.predictedMs, a.budgetMs,
                            vfg ? FgCost(cc, FgMethod::Vfg, a.fgQuality, a.multiplier, 1.0) : 0.0, a.stoppedAt.c_str());
                }
                check(p1 && p2 && p3, L"DirectML VFG probe 120 / 240 Hz: never above 8x, no VFG without the capability, the pick within budget");
                // P657: Auto plans the quality pushcore runs for DirectML VFG (1..2, dmlvfg::ClampQuality), so the plan's cost is what runs
                check(q12 && smVfg > 0, L"DirectML VFG probe: every VFG pick at quality 1..2 (what pushcore runs)", std::format(L"{} Prefer smoothness VFG picks", smVfg));
                {   // sensitivity arm: P654's old Prefer smoothness picks (planned at Low), pinned: at the quality that runs they do not fit,
                    // and Auto no longer picks them (the old planning: q0 within budget -> this fails)
                    struct Old { uint32_t f; const wchar_t* name; bool big; int mult; };
                    bool over = true, moved = true;
                    for (const Old o : { Old{ kRdna2, L"AMD Radeon RX 6600", false, 2 }, Old{ kRdna2, L"AMD Radeon RX 6600", true, 3 },
                                         Old{ kIntel, L"Intel Arc B580", false, 4 }, Old{ kRdna4, L"AMD Radeon RX 9070 XT", false, 5 } })
                        for (double hz : { 120.0, 240.0 }) {
                            Gpu gg = Family(o.f, o.name); gg.available |= 1u << kCapVfg;
                            Costs cc; cc.card = CardFactor(gg.name, gg.family);
                            const Display dh{ hz == 120.0 ? L"4K 120" : L"4K 240", hz, 3840, 2160, false };
                            const Source sp{ o.big ? 3840u : 1920u, o.big ? 2160u : 1080u, 23.976, false, 0.5 };
                            Settings pin = Ladder(); pin.smoother = o.mult; pin.fgMethod = FgMethod::Vfg;
                            const Choice pc = Decide(pin, sp, dh, cc, gg), a = Decide(Ladder(), sp, dh, cc, gg);
                            over = over && pc.fgMethod == FgMethod::Vfg && pc.multiplier == o.mult && pc.fgQuality >= 1 && pc.predictedMs > pc.budgetMs;
                            moved = moved && !(a.fgMethod == FgMethod::Vfg && a.multiplier >= o.mult);
                            wprintf(L"  DirectML VFG old pick: %ls %.0f Hz %ls pinned %dx -> q%d %.1f of %.1f ms; Auto now %ls %dx q%d %.1f ms\n", o.name, hz, o.big ? L"2160p" : L"1080p",
                                    o.mult, pc.fgQuality, pc.predictedMs, pc.budgetMs, a.multiplier >= 2 ? FgMethodLabel(a.fgMethod, gg) : L"off", a.multiplier, a.fgQuality, a.predictedMs);
                        }
                    check(over && moved, L"DirectML VFG (sensitivity): P654's Prefer smoothness picks cost over budget at the quality that runs; Auto picks a lower multiplier");
                }
                bool nvId = true;   // NVIDIA and an unknown GPU: the tiers and the quality exactly as before
                for (uint32_t f : { kRtx50, kRtx40, kRtx30, kRtx20, kGtx, kFamUnknown }) for (int lite = 0; lite < 2; ++lite)
                    for (FgMethod m : { FgMethod::Vfg, FgMethod::Dlssg, FgMethod::PushFlow, FgMethod::Fsr })
                        for (FgQuality q : { FgQuality::Auto, FgQuality::Low, FgQuality::Medium, FgQuality::High }) {
                            if ((f == kRtx20 || f == kGtx) && m == FgMethod::Vfg) continue;   // P832: DirectML VFG there (its own rows)
                            Gpu gg = Family(kRtx50, L"x"); gg.family = f; if (!lite) gg.available &= ~(1u << kCapDlssgLite);
                            const Tiers a = TiersOf(m, q, gg), b = TiersOf(m, q, gg.has(kCapDlssgLite));
                            nvId = nvId && a.base == b.base && a.upgrade == b.upgrade && a.fallback == b.fallback && RunQuality(m, 0, gg) == 0 && !DmlVfg(m, gg);
                        }
                const Tiers dt = TiersOf(FgMethod::Vfg, FgQuality::Auto, Family(kRdna2, L"x")), dl = TiersOf(FgMethod::Vfg, FgQuality::Low, Family(kIntel, L"x"));
                check(nvId && dt.base == 1 && dt.upgrade == 2 && dt.fallback == 1 && dl.base == 1 && TiersOf(FgMethod::Vfg, FgQuality::Auto, false).fallback == 0
                      && TiersOf(FgMethod::PushFlow, FgQuality::Auto, Family(kRdna2, L"x")).fallback == 0,
                      L"DirectML VFG tiers 1 / 2 / 1 (pinned Low runs Medium); NVIDIA, unknown GPU and PushFlow tiers unchanged");
                Gpu lab = Family(kRdna4, L"x"), labI = Family(kIntel, L"x"), unk = Family(kRtx50, L"x"); unk.family = kFamUnknown;
                check(std::wstring(FgMethodLabel(FgMethod::Vfg, lab)) == L"DirectML VFG (Experimental)" && std::wstring(FgMethodLabel(FgMethod::Vfg, labI)) == L"DirectML VFG (Experimental)"
                      && std::wstring(FgMethodLabel(FgMethod::Vfg, Family(kRtx50, L"x"))) == L"NVIDIA VFG" && std::wstring(FgMethodLabel(FgMethod::Vfg, unk)) == L"NVIDIA VFG"
                      && std::wstring(FgMethodLabel(FgMethod::PushFlow, lab)) == L"PushFlow", L"labels: VFG off NVIDIA = DirectML VFG (Experimental); NVIDIA / unknown / other methods unchanged");
                {   // P669: Prefer visuals' "cannot reach 2x at any RTX VSR level" note names only the VFG qualities tried: DirectML
                    // runs 1..2 (no Low); NVIDIA keeps "High, Medium and Low" (sensitivity arm). RTX VSR is forced on the AMD card to reach the branch
                    Gpu da = Family(kRdna2, L"AMD Radeon RX 6600"); da.available |= (1u << kCapVfg) | (1u << kCapRtxVsr); da.reason[kCapRtxVsr].clear();
                    Gpu nv = Family(kRtx50, L"NVIDIA GeForce RTX 5090"); nv.available |= 1u << kCapVfg;
                    Costs heavyCard; heavyCard.card = 60.0;
                    const Source s1080{ 1920, 1080, 23.976, false, 0.5 };
                    const Choice ca = Decide({}, s1080, d4k, heavyCard, da), cn = Decide({}, s1080, d4k, heavyCard, nv);
                    const bool dOk = ca.multiplier < 2 && ca.stoppedAt.find(L"VFG High and Medium cannot reach 2x at any RTX VSR level") == 0 && ca.stoppedAt.find(L"Low cannot") == std::wstring::npos;
                    const bool nOk = cn.multiplier < 2 && cn.stoppedAt.find(L"VFG High, Medium and Low cannot reach 2x at any RTX VSR level") == 0;
                    check(dOk && nOk, L"Prefer visuals note: DirectML VFG names High and Medium only; NVIDIA High, Medium and Low (sensitivity arm)",
                          std::format(L"DML: {} | NVIDIA: {}", ca.stoppedAt.substr(0, 80), cn.stoppedAt.substr(0, 80)));
                }
            }
            Gpu rtx = Family(kRtx40, L"NVIDIA GeForce RTX 4070"); rtx.available |= (1u << kCapXefg) | (1u << kCapXessSr);
            const Choice r1 = Decide({}, film, d4k, cold, rtx);
            Gpu rx7 = Family(kRdna3, L"AMD Radeon RX 7800 XT"); rx7.available |= (1u << kCapXefg) | (1u << kCapXessSr);
            const Choice r2 = Decide({}, film, d4k, cold, rx7);
            check(r1.fgMethod != FgMethod::XeFg && r1.srMethod != Upscaler::Xess && r2.fgMethod != FgMethod::XeFg && r2.srMethod != Upscaler::Xess,
                  L"RTX 40 / RX 7000 with XeSS installed: their own better methods stay", r1.smootherNote + L" | " + r2.smootherNote);
        }
        wprintf(L"  intel video: %d failed\n", fails);
    }
    // ---- Learned costs across sessions (PushMpcLearned.h): foreign GPU load must not lower later picks for good ----
    // Each simulated session: a new session number, the saved values into Costs (as LoadLearned), Decide at the start of
    // the file; the running key is measured at the card's true ratio times this session's load; under load the session
    // steps down in-session (Decide again with that measurement, the new key measured too); then the session's values go
    // into the histories (as SaveLearned). "Old rule" = the 1.0 behaviour: the saved value is the session's last value.
    int learnFails = 0;
    {
        auto check = [&](bool ok, const std::wstring& what, const std::wstring& detail = L"") {
            wprintf(L"  %-96ls [%ls]  %ls\n", what.c_str(), ok ? L"PASS" : L"FAIL", detail.c_str());
            if (!ok) ++learnFails;
        };
        const Gpu g5090 = Family(kRtx50, L"NVIDIA GeForce RTX 5090");
        const Source film{ 1920, 1080, 23.976, false, 0.5 };
        const Display disp{ L"4K 240", 239.96, 3840, 2160, false };
        auto pickStr = [](const Choice& c) { return std::format(L"{} q{} x{}", FgMethodLabel(c.fgMethod), c.fgQuality, c.multiplier); };
        auto same = [](const Choice& a, const Choice& b) { return a.fgMethod == b.fgMethod && a.fgQuality == b.fgQuality && a.multiplier == b.multiplier && a.sr == b.sr && a.srLevel == b.srLevel; };
        struct Sim {
            learned::Values v;                 // the new rules (the Learned key)
            std::map<int, double> old;         // the old rule: per key the last session's value
            std::vector<Choice> starts, startsOld;
            int lowered = 0, loweredOld = 0;   // sessions whose start pick was stepped down in-session (a rebuild while playing)
        };
        // one session: trueRatio per key (default 1.0), load factor for this session's measurements
        auto session = [&](Sim& s, double load, const std::map<int, double>& trueRatio, double defaultRatio, const Source& src = Source{ 1920, 1080, 23.976, false, 0.5 }) {
            auto ratio = [&](int k) { auto it = trueRatio.find(k); return (it == trueRatio.end() ? defaultRatio : it->second) * load; };
            auto run = [&](Costs c, std::map<int, double>& measured, int& lowered) {
                Choice ch = Decide({}, src, disp, c, g5090);
                const Choice start = ch;
                for (int step = 0; step < 6; ++step) {   // in-session: the running key measured, Decide again until it stays
                    if (ch.multiplier < 2) break;
                    const int k = FgKeyOf(ch.fgMethod, ch.fgQuality);
                    measured[k] = ratio(k); c.fgScale[k] = ratio(k); c.fgLearned[k] = true;
                    const Choice next = Decide({}, src, disp, c, g5090);
                    if (same(next, ch)) break;
                    ch = next;
                }
                if (ch.multiplier < start.multiplier || ch.fgQuality < start.fgQuality) ++lowered;
                return start;
            };
            // new rules
            const uint32_t sid = learned::BeginSession(s.v);
            Costs c; learned::LoadBench(s.v, sid, c); ApplyMeasuredCard(c); learned::LoadCosts(s.v, sid, c);
            std::map<int, double> m;
            s.starts.push_back(run(c, m, s.lowered));
            std::map<std::wstring, double> named;
            for (auto& [k, x] : m) named[std::format(L"FgScale{}", k)] = x;
            learned::SaveSession(s.v, sid, named, c);
            // old rule
            Costs o; for (auto& [k, x] : s.old) { o.fgScale[k] = x; o.fgLearned[k] = true; }
            std::map<int, double> mo;
            s.startsOld.push_back(run(o, mo, s.loweredOld));
            for (auto& [k, x] : mo) s.old[k] = x;
        };
        // 1. a loaded session between clean ones: the next clean session picks what it picked before the load
        {
            Sim s;
            session(s, 1.0, {}, 1.0); session(s, 1.0, {}, 1.0);
            session(s, 2.5, {}, 1.0);   // other programs load the GPU: everything measures 2.5x slower
            for (int i = 0; i < 4; ++i) session(s, 1.0, {}, 1.0);
            const Choice& before = s.starts[1];
            bool back = true; for (size_t i = 3; i < s.starts.size(); ++i) back = back && same(s.starts[i], before);
            check(back, L"learned: a loaded session, then clean ones: the picks return to the original at once", pickStr(before) + L" -> " + pickStr(s.starts[3]));
            check(!same(s.startsOld[3], s.startsOld[1]), L"learned (control): the old rule starts the next clean file lowered", pickStr(s.startsOld[1]) + L" -> " + pickStr(s.startsOld[3]));
        }
        // 2. three loaded sessions in a row ARE how the card does then: the values rise; clean sessions bring them back
        //    for the keys that run, and a key Auto no longer runs goes back to its prior after 20 sessions
        {
            Sim s;
            session(s, 1.0, {}, 1.0);
            for (int i = 0; i < 3; ++i) session(s, 2.5, {}, 1.0);
            const Choice lowered = s.starts.back();
            session(s, 2.5, {}, 1.0);
            check(!same(s.starts.back(), s.starts[0]), L"learned: three loaded sessions in a row: the slower values are saved", pickStr(s.starts.back()));
            for (int i = 0; i < 22; ++i) session(s, 1.0, {}, 1.0);
            check(same(s.starts.back(), s.starts[0]), L"learned: ...and 22 clean sessions later the original pick is back (faster values at once, unused ones expire)", pickStr(s.starts.back()));
            (void)lowered;
        }
        // 3. a genuinely slower card (every key 1.6x the prior, every session): converges and then stays (no per-file flapping)
        {
            Sim s;
            for (int i = 0; i < 12; ++i) session(s, 1.0, {}, 1.6);
            Costs ideal; for (int k = 0; k < kFgKeys; ++k) { ideal.fgScale[k] = 1.6; ideal.fgLearned[k] = true; }
            const Choice target = Decide({}, film, disp, ideal, g5090);
            int firstStable = -1;
            for (int i = 0; i < 12; ++i) {
                bool rest = true; for (int j = i; j < 12; ++j) rest = rest && same(s.starts[j], s.starts[i]);
                if (rest) { firstStable = i; break; }
            }
            check(firstStable >= 0 && firstStable <= 6 && same(s.starts.back(), target),
                  std::format(L"learned: a slower card converges by session {} to the pick its true costs give, then stays", firstStable + 1), pickStr(s.starts.back()) + L" / " + pickStr(target));
        }
        // 3b. mixed content: two kinds of file alternate on the same frame generation key with different true ratios
        //     (the prior model is not exact across sizes); how often a file's start pick has to be stepped down while playing
        {
            Sim s;
            const Source a{ 1920, 1080, 23.976, false, 0.5 }, b{ 1280, 720, 23.976, false, 0.5 };
            for (int i = 0; i < 12; ++i) session(s, 1.0, {}, i % 2 ? 1.35 : 0.85, i % 2 ? b : a);
            check(s.lowered <= s.loweredOld + 1, std::format(L"learned: mixed content (two files alternating, true ratio 0.85 / 1.35): stepped down while playing in {} of 12 sessions (old rule {})", s.lowered, s.loweredOld),
                  pickStr(s.starts[10]) + L" / " + pickStr(s.starts[11]));
        }
        // 4. steady unloaded input: the same start picks as the old rule (cards at or faster than the priors at once;
        //    slower than the priors from the 3rd session on, the sessions before start on the priors)
        {
            Sim fast, slow;
            for (int i = 0; i < 8; ++i) { session(fast, 1.0, {}, 0.85); session(slow, 1.0, {}, 1.25); }
            bool sameFast = true, sameSlow = true;
            for (size_t i = 0; i < fast.starts.size(); ++i) sameFast = sameFast && same(fast.starts[i], fast.startsOld[i]);
            for (size_t i = 3; i < slow.starts.size(); ++i) sameSlow = sameSlow && same(slow.starts[i], slow.startsOld[i]);
            check(sameFast, L"learned: steady unloaded input, card at/above the priors: the same picks as the old rule in every session", pickStr(fast.starts.back()));
            check(sameSlow, L"learned: steady unloaded input, card slower than the priors: the same picks as the old rule from the 4th session on", pickStr(slow.starts.back()));
        }
        // 5. the rules themselves
        {
            learned::Values v; v[L"Gpu"] = L"x"; v[L"Model"] = L"3"; v[L"FgScale3"] = L"2.000";
            const learned::Values before = v;
            check(learned::OldModelKey(v) == L"model3", L"learned: model 3 values go to the subkey model3 (kept, not deleted)");
            learned::Reset(v, L"x");
            check(v.count(L"FgScale3") == 0 && learned::Get(v, L"Model") == learned::kModel && learned::OldModelKey(v).empty() && learned::OldModelKey(before) == L"model3",
                  L"learned: model 4 starts over; nothing to keep once on model 4");
            check(learned::OldModelKey(learned::Values{}).empty(), L"learned: an empty key has nothing to keep");
            std::vector<learned::Entry> h;
            learned::Record(h, 1, 1.0); learned::Record(h, 2, 3.0); double x = 0;
            check(learned::Resolve(h, 2, 1.0, x) && x == 1.0, L"learned: a slower session does not raise the saved value");
            learned::Record(h, 3, 3.0); learned::Record(h, 4, 3.0);
            check(learned::Resolve(h, 4, 1.0, x) && x == 3.0, L"learned: three slower sessions in a row do");
            learned::Record(h, 5, 0.9);
            check(learned::Resolve(h, 5, 1.0, x) && x == 0.9, L"learned: a faster session lowers it at once");
            learned::Record(h, 5, 1.1);
            check(h.size() == 3 && learned::Resolve(h, 5, 1.0, x) && x == 1.1, L"learned: periodic saves replace the session's own entry");
            std::vector<learned::Entry> one; learned::Record(one, 10, 2.0);
            check(!learned::Resolve(one, 10, 1.0, x), L"learned: one session slower than the prior is not trusted (the prior stays)");
            std::vector<learned::Entry> st = { { 1, 2.0 }, { 2, 2.0 }, { 3, 2.0 } };
            check(learned::Resolve(st, 20, 1.0, x) && x == 2.0 && !learned::Resolve(st, 23, 1.0, x), L"learned: a value not measured for 20 sessions goes back to the prior");
            check(learned::Encode(learned::Decode(L"7:1.2500;9:0.5000")) == L"7:1.2500;9:0.5000", L"learned: the history text round-trips");
            // the PushFlow speed test: median results, first run trusted, faster replaces, slower only when 3 runs agree
            learned::Values b; double f[3] = { 6, 6, 6 }, n[3] = { 4, 4, 4 }, r[3] = { 1, 1, 1 };
            learned::RecordBench(b, 1, f, n, r);
            Costs c; check(learned::LoadBench(b, 1, c) && c.pfFirst[1] == 6 && c.pfRebuildBenched, L"speed test: the first run is taken (it measures this card)");
            double f2[3] = { 5, 5, 5 }; learned::RecordBench(b, 11, f2, n, r); learned::LoadBench(b, 11, c);
            check(c.pfFirst[1] == 5, L"speed test: a faster rerun replaces it");
            double f3[3] = { 9, 9, 9 }; learned::RecordBench(b, 21, f3, n, r); learned::LoadBench(b, 21, c);
            check(c.pfFirst[1] == 5, L"speed test: one slower rerun does not");
            check(learned::LoadBench(b, 21 + 40, c) && c.pfFirst[1] == 5, L"speed test: its results never expire (40 sessions later still the card's own)");
        }
        // round 12b: the sign hold's cost is learned apart (Signs4kMs), never folded into base4k (window 9, F2L: the
        // graph's rest went 0.45 -> 2.85 ms with the sign hold on; the inflated Base4kMs was saved and used for every video,
        // and Decide added the sign-hold prior on top)
        {
            Costs c;   // a session that first measured live action (sign hold off): base4k
            check(LearnRest(c, 0.45, false, false) == RestLearned::Base && c.learnedBase && std::fabs(c.base4k - 0.45) < 1e-9 && !c.learnedSigns && c.signs4k == kSignsMs4k
                  && Costs{}.signs4k == kSignsMs4k, L"learned signs: sign hold off: the rest is base4k; the sign hold keeps its prior");
            bool baseKept = true;
            for (int i = 0; i < 6; ++i) { LearnRest(c, 2.85, true, true); baseKept = baseKept && std::fabs(c.base4k - 0.45) < 1e-9; }
            check(baseKept && c.learnedSigns && std::fabs(c.signs4k - 2.40) < 1e-9, L"learned signs: sign hold on: base4k is left alone, the rest minus base4k is the sign hold's",
                  std::format(L"base {:.2f}, sign hold {:.2f} ms", c.base4k, c.signs4k));
            // a stored base4k from before this rule may hold a sign hold's cost: measured against the prior then
            Costs old; old.base4k = 2.85; old.learnedBase = true;
            LearnRest(old, 2.85, true, false);
            check(old.base4k == 2.85 && std::fabs(old.signs4k - (2.85 - Costs{}.base4k)) < 1e-9, L"learned signs: no base measured this session: against the prior base (a stored one may be inflated)",
                  std::format(L"sign hold {:.2f} ms", old.signs4k));
            Costs tiny; tiny.base4k = 0.5; LearnRest(tiny, 0.3, true, true);
            Costs bad; const RestLearned bl = LearnRest(bad, std::nan(""), true, true);
            check(tiny.signs4k == kSigns4kMin && bl == RestLearned::None && !bad.learnedSigns && !bad.learnedBase, L"learned signs: a rest under base4k is no cost (the stored floor); not a number: nothing learned");
            // kept like the other learned costs: slower than the prior only once 3 sessions agree; a key from before has none
            learned::Values v; learned::Reset(v, L"gpu");
            int loadedAt = 0;
            for (int sn = 1; sn <= 3; ++sn) {
                const uint32_t sid = learned::BeginSession(v);
                Costs cs; learned::LoadCosts(v, sid, cs);
                if (cs.learnedSigns && !loadedAt) loadedAt = sn;
                learned::SaveSession(v, sid, { { L"Signs4kMs", 2.40 } }, cs);
            }
            const uint32_t s4 = learned::BeginSession(v);
            Costs c4; learned::LoadCosts(v, s4, c4);
            check(loadedAt == 0 && c4.learnedSigns && std::fabs(c4.signs4k - 2.40) < 1e-9 && learned::Get(v, L"Signs4kMs") == L"2.4000",
                  L"learned signs: saved as Signs4kMs, trusted above the prior once 3 sessions agree", std::format(L"session 4: {:.2f} ms", c4.signs4k));
            learned::Values pre; learned::Reset(pre, L"gpu"); pre[L"Base4kMs.h"] = L"1:0.6000;2:0.6000;3:0.6000"; pre[L"Base4kMs"] = L"0.6000";
            const uint32_t sp = learned::BeginSession(pre);
            Costs cp; const int np = learned::LoadCosts(pre, sp, cp);
            check(np == 1 && cp.learnedBase && cp.base4k == 0.6 && !cp.learnedSigns && cp.signs4k == kSignsMs4k, L"learned signs: a Learned key from before (no Signs4kMs) loads as before, the sign hold on its prior");
            // Decide counts the measured sign hold in place of the prior; with the cost out of base4k the plan is the
            // measured rest once (before: base4k 2.85 + the 0.45 prior)
            Source an{ 1920, 1080, 23.976, false, 0.011 }; an.contentClass = 1; an.contentConf = 0.96f;
            Settings ten; ten.smoother = 10; ten.sharper = 2;
            Costs pri; Costs meas; meas.signs4k = 2.40; meas.learnedSigns = true;
            Costs before; before.base4k = 2.85; before.learnedBase = true;
            const Choice dp = Decide(ten, an, d4kVrr, pri, {}), dm = Decide(ten, an, d4kVrr, meas, {}), db = Decide(ten, an, d4kVrr, before, {});
            auto plan = [](const Choice& x, const Costs& k) { return x.predictedMs - (x.guardFlow ? k.guardFlow * k.card : 0.0); };   // without the guard's flow (taken when it fits)
            check((dp.holdFlags & 4u) && (dm.holdFlags & 4u) && std::fabs((plan(dm, meas) - plan(dp, pri)) - (2.40 - kSignsMs4k)) < 1e-6 && std::fabs((plan(db, before) - plan(dm, meas)) - kSignsMs4k) < 1e-6,
                  L"learned signs: Decide uses the measured sign hold; the sign hold counted once (0.45 ms under the old fold)",
                  std::format(L"10x without the guard's flow: prior {:.2f}, measured {:.2f}, old fold {:.2f} ms", plan(dp, pri), plan(dm, meas), plan(db, before)));
        }
        wprintf(L"  learned: %d failed\n", learnFails);
    }
    // ---- round 6: the armed held-frame route's measured work in Auto and FG admission; FG admission and a hold compose
    int routeFails = 0;
    {
        wprintf(L"\n[round 6: route cost, admission and the hold compose]\n");
        auto check = [&](bool ok, const std::wstring& what, const std::wstring& detail = L"") {
            wprintf(L"  %-74ls [%ls]%ls%ls\n", what.c_str(), ok ? L"PASS" : L"FAIL", detail.empty() ? L"" : L"  ", detail.c_str()); routeFails += ok ? 0 : 1; };
        // RouteMeanMs: median per event x the share of frames it runs on; nothing measured = 0
        RouteCost none;
        check(RouteMeanMs(none) == 0.0, L"route cost: nothing measured adds nothing");
        RouteCost f2; f2.testMs = 0.3; f2.repairMs = 3.0; f2.repairShare = 0.67; f2.composeMs = 2.0; f2.composeShare = 0.01;
        check(std::fabs(RouteMeanMs(f2) - (0.3 + 3.0 * 0.67 + 2.0 * 0.01)) < 1e-9, L"route cost: test + repair x its share + compose x its share", std::format(L"{:.3f} ms", RouteMeanMs(f2)));
        RouteCost odd; odd.repairMs = 3.0; odd.repairShare = std::nan(""); odd.composeMs = -1; odd.composeShare = 1; odd.testMs = std::numeric_limits<double>::infinity();
        check(RouteMeanMs(odd) == 0.0, L"route cost: a share that is not a number, a cost < 0 or not finite count as not measured");
        RouteCost over; over.repairMs = 3.0; over.repairShare = 2.0;
        check(RouteMeanMs(over) == 3.0, L"route cost: a share is at most 1");
        // Decide (round 10, the user's "Count the cost"): the term counts in every plan with frame generation, as its own
        // term (the learned costs are not touched). The source of mpcfix F2 (anime2s: 1080p drawn animation, a streaming
        // bitrate, upscaled to the 4K 240 Hz screen) on this machine's priors; the route at F2's measured 3.2 ms (window 3,
        // run 20261130-064126: test, repair x its share, compose x its share)
        Source anime{ 1920, 1080, 23.976, false, 0.011 }; anime.contentClass = 1; anime.contentConf = 0.96f;
        const Costs base{};
        RouteCost f2w3; f2w3.testMs = 0.35; f2w3.repairMs = 4.1; f2w3.repairShare = 0.66; f2w3.composeMs = 1.2; f2w3.composeShare = 0.08;
        const double f2Ms = RouteMeanMs(f2w3);
        for (const Display& disp : { d4k, d4kVrr }) {
            const std::wstring dn = disp.vrr ? L"240 Hz VRR" : L"240 Hz fixed";
            Settings lm = LadderMed(); lm.lineArt = 1;   // P27: line art pinned on (off in Auto): the route-cost rules with it
            lm.upscaler = Upscaler::Rtx;   // P302: the route-cost rules on the upscaler these rows were written for (Auto now picks the anime one above DVD size)
            const Choice without = Decide(lm, anime, disp, base, {});
            Source armed = anime; armed.route = f2w3;
            const Choice with = Decide(lm, armed, disp, base, {});
            // not armed: VRR 10x (the refresh is the limit). At the fixed refresh line-art protection now stays on (round 11)
            // and on these priors 10x with it misses its 1 ms spare: the highest even cadence that fits with it
            check((disp.vrr ? without.multiplier == 10 : without.multiplier >= 2 && CadenceEven(disp.refreshHz, anime.fps * without.multiplier)) && without.routeMs == 0.0
                  && (without.holdFlags & 6u) == 6u, L"Decide F2 " + dn + L": not armed: VRR 10x; fixed: an even cadence that fits with line art + sign hold on",
                  std::format(L"{}x {:.1f} of {:.1f} ms [{}]", without.multiplier, without.predictedMs, without.budgetMs, without.stoppedAt));
            // the plan with the route fits. Frame generation first; deband Auto gives way before a frame generation step;
            // line-art protection and the sign hold stay on and the multiplier drops instead (round 11, the user's "Allow
            // the multiplier to drop"); VSR and the cut guard's optical flow take what is left. At the fixed refresh 10x
            // needs its 1 ms spare and does not fit (a lower multiplier)
            check(with.predictedMs <= with.budgetMs && std::fabs(with.routeMs - f2Ms) < 1e-9 && with.multiplier >= 2 && with.multiplier <= without.multiplier
                  && (with.multiplier < without.multiplier ? with.stoppedAt.find(L"held-frame route") != std::wstring::npos
                                                           : with.predictedMs - with.routeMs <= without.predictedMs + 1e-6),
                  L"Decide F2 " + dn + L": with the armed route's measured work the plan fits (a lower multiplier named where Auto stopped, else less of the rest)",
                  std::format(L"{}x VSR L{} flow {} holds {} {:.1f} of {:.1f} ms (route {:.2f}; without: {}x L{} flow {} holds {} {:.1f}) [{}]{}", with.multiplier, with.srLevel, with.guardFlow, with.holdFlags,
                              with.predictedMs, with.budgetMs, with.routeMs, without.multiplier, without.srLevel, without.guardFlow, without.holdFlags, without.predictedMs, with.stoppedAt, with.animModeNote));
            check((with.holdFlags & 6u) == (without.holdFlags & 6u) && (with.holdFlags & 6u) == 6u,
                  L"Decide F2 " + dn + L": line art + sign hold stay on with the route armed (decision 8: the multiplier gives way, not them)",
                  std::format(L"{}x holds {} (not armed: {}x holds {}){}", with.multiplier, with.holdFlags, without.multiplier, without.holdFlags, with.animModeNote));
            if (!disp.vrr) check(with.multiplier <= without.multiplier && with.multiplier < 10 && CadenceEven(disp.refreshHz, anime.fps * with.multiplier),
                                 L"Decide F2 " + dn + L": 10x does not fit with the route: an even cadence among those that fit",
                                 std::format(L"{}x = {:.1f} fps at {:.2f} Hz", with.multiplier, anime.fps * with.multiplier, disp.refreshHz));
            // a route that leaves 10x no room even at the lowest VSR level: the largest multiplier that fits with it
            Source armed2 = anime; armed2.route = f2w3; armed2.route.repairMs = 8.0;
            const Choice w2 = Decide(lm, armed2, disp, base, {});
            Settings fixedUp; fixedUp.preset = AutoPreset::Smoothness; fixedUp.fgQuality = FgQuality::Medium; fixedUp.smoother = w2.multiplier + 1;
            const Choice up1 = Decide(fixedUp, armed2, disp, base, {});
            check(w2.multiplier >= 2 && (disp.vrr ? w2.multiplier < without.multiplier : w2.multiplier <= without.multiplier) && w2.predictedMs <= w2.budgetMs && (!disp.vrr || up1.predictedMs > up1.budgetMs),
                  L"Decide F2 " + dn + L": a route over 10x's room at any VSR level: the highest multiplier that fits with it",
                  std::format(L"{}x {:.1f} of {:.1f} ms (route {:.2f}); {}x would take {:.1f}", w2.multiplier, w2.predictedMs, w2.budgetMs, w2.routeMs, up1.multiplier, up1.predictedMs));
            // disarmed (RouteWatch's Term is empty again): the choice before the arm comes back
            const Choice back = Decide(lm, anime, disp, base, {});
            check(back.multiplier == without.multiplier && back.predictedMs == without.predictedMs, L"Decide F2 " + dn + L": the route disarmed: back to the choice before it");
            // a faster GPU (the same work at half the time: a prior factor 0.5) keeps 10x with the same route cost
            Costs fast = base; fast.card = 0.5;
            const Choice f = Decide(lm, armed, disp, fast, {});
            check(f.multiplier == 10 && f.routeMs > 0, L"Decide F2 " + dn + L": a faster GPU keeps 10x with the route counted",
                  std::format(L"{}x {:.1f} of {:.1f} ms", f.multiplier, f.predictedMs, f.budgetMs));
            // a fixed Smoother stays the user's: the route term never moves it
            Settings five; five.preset = AutoPreset::Smoothness; five.smoother = 5;
            check(Decide(five, armed, disp, base, {}).multiplier == 5 && Decide(five, anime, disp, base, {}).multiplier == 5, L"Decide F2 " + dn + L": a fixed Smoother stays as set with the route counted");
        }
        {   // P305, the user's decision (12-05): when Auto's anime upscaler costs a frame generation step beside the driver's
            // VSR, the presets decide: Prefer visuals keeps the anime upscaler at the lower step, Prefer smoothness the
            // higher step with the driver's VSR. F2's input (1080p drawn, 4K 240 Hz VRR) with the upscaler on Auto; the
            // reference is the same input without the anime upscaler. FG quality Medium in both (the step the cost estimate
            // shows for F2: 10x -> 9x); on the default quality this input loses no step (the anime upscaler then stays)
            Settings vis; vis.fgQuality = FgQuality::Medium; Settings smo = vis; smo.preset = AutoPreset::Smoothness;
            Gpu noAnime; noAnime.available &= ~(1u << kCapAnimeSr);
            const Choice vRef = Decide(vis, anime, d4kVrr, base, noAnime), sRef = Decide(smo, anime, d4kVrr, base, noAnime);
            const Choice cv = Decide(vis, anime, d4kVrr, base, {}), cs = Decide(smo, anime, d4kVrr, base, {});
            check(cv.srMethod == Upscaler::Anime && cv.animeModel >= 0 && cv.multiplier < vRef.multiplier && vRef.srMethod == Upscaler::Rtx
                  && cv.animeSrNote.find(std::format(L"frame generation {}x instead of {}x: Prefer visuals keeps the anime upscaler", cv.multiplier, vRef.multiplier)) != std::wstring::npos,
                  L"anime SR (P305): Prefer visuals: the anime upscaler at one frame generation step lower (said so)",
                  std::format(L"{}x anime vs {}x RTX VSR: {}", cv.multiplier, vRef.multiplier, cv.animeSrNote));
            check(cs.srMethod == Upscaler::Rtx && cs.animeModel < 0 && cs.multiplier == sRef.multiplier && sRef.multiplier > cv.multiplier
                  && cs.animeSrNote.find(L"candidate ") == 0 && cs.animeSrNote.find(std::format(L"Prefer smoothness keeps {}x with the driver's Video Super Resolution", cs.multiplier)) != std::wstring::npos,
                  L"anime SR (P305): Prefer smoothness: the same input keeps the higher step with the driver's VSR (the candidate named)",
                  std::format(L"{}x ({}): {}", cs.multiplier, cs.srMethod == Upscaler::Rtx ? L"RTX VSR" : L"other", cs.animeSrNote));
            Source dvdA = anime; dvdA.w = 720; dvdA.h = 480;
            const Choice dv = Decide(vis, dvdA, d4kVrr, base, {}), ds = Decide(smo, dvdA, d4kVrr, base, {});
            check(dv.srMethod == Upscaler::Rtx && ds.srMethod == Upscaler::Rtx && dv.animeSrNote.find(L"DVD size and below") != std::wstring::npos
                  && ds.animeSrNote.find(L"DVD size and below") != std::wstring::npos,
                  L"anime SR (P305): DVD size keeps the driver's VSR under both presets", dv.animeSrNote + L" | " + ds.animeSrNote);
            Settings pvA = vis, psA = smo, pvR = vis, psR = smo;
            pvA.upscaler = psA.upscaler = Upscaler::Anime; pvR.upscaler = psR.upscaler = Upscaler::Rtx;
            const Choice pa1 = Decide(pvA, anime, d4kVrr, base, {}), pa2 = Decide(psA, anime, d4kVrr, base, {});
            const Choice pr1 = Decide(pvR, anime, d4kVrr, base, {}), pr2 = Decide(psR, anime, d4kVrr, base, {});
            check(pa1.srMethod == Upscaler::Anime && pa2.srMethod == Upscaler::Anime && pr1.srMethod == Upscaler::Rtx && pr2.srMethod == Upscaler::Rtx
                  && pa2.animeSrNote.find(L"Prefer smoothness") == std::wstring::npos,
                  L"anime SR (P305): a pinned upscaler wins under both presets (anime pinned keeps the lower step under Prefer smoothness)",
                  std::format(L"anime pinned {}x / {}x, RTX VSR pinned {}x / {}x", pa1.multiplier, pa2.multiplier, pr1.multiplier, pr2.multiplier));
            // Intel VSR follows the same preset rule (the Intel branch's anime trial)
            Gpu iv = Family(kIntel, L"Intel Arc B580"); iv.available |= (1u << kCapAnimeSr) | (1u << kCapIvsr); iv.reason[kCapAnimeSr].clear(); iv.reason[kCapIvsr].clear();
            const Choice ivv = Decide(vis, anime, d4kVrr, base, iv), ivs = Decide(smo, anime, d4kVrr, base, iv);
            check(ivv.srMethod == Upscaler::Anime && (ivs.srMethod == Upscaler::Anime ? ivs.multiplier >= ivv.multiplier : ivs.multiplier > ivv.multiplier && ivs.animeSrNote.find(L"Prefer smoothness keeps") != std::wstring::npos),
                  L"anime SR (P305): Intel VSR: Prefer visuals keeps the anime upscaler; Prefer smoothness gives it up only for a higher step",
                  std::format(L"visuals {}x, smoothness {}x ({}): {}", ivv.multiplier, ivs.multiplier, ivs.srMethod == Upscaler::Anime ? L"anime" : L"driver", ivs.animeSrNote));
        }
        const Source anime1080{ 1920, 1080, 23.976, false, 0.5 };
        const Choice noRoute = Decide({}, anime1080, d4k, base, {});
        Source heavy = anime1080; heavy.route.repairMs = noRoute.budgetMs; heavy.route.repairShare = 1.0;
        const Choice h = Decide({}, heavy, d4k, base, {});
        check(h.multiplier < 2, L"Decide: a route that takes the whole budget leaves no room for frame generation", std::format(L"{}x (without {}x): {}", h.multiplier, noRoute.multiplier, h.stoppedAt));
        Source tiny = anime1080; tiny.route.repairMs = 1e-3; tiny.route.repairShare = 1.0;
        check(Decide({}, tiny, d4k, base, {}).multiplier == noRoute.multiplier, L"Decide: a route that costs next to nothing changes nothing");
        // Round 12b: the line-art compose is part of the hold compose, so a counted term whose compose carried line art
        // (RouteCost.lineInCompose, from pushcore's composeLine) already holds it; Decide no longer adds its line-art prior
        // on top (mpcfix F2L, window 9: 0.49 ms per source frame in the term beside the 1.8 ms prior at 10x)
        {
            RouteCost f2l; f2l.testMs = 0.35; f2l.repairMs = 4.1; f2l.repairShare = 0.66; f2l.composeMs = 0.49; f2l.composeShare = 1.0;
            RouteCost f2lLine = f2l; f2lLine.lineInCompose = true;
            Settings ten; ten.smoother = 10; ten.sharper = 2; ten.fgQuality = FgQuality::Low; ten.lineArt = 1;   // P27: line art pinned on; fixed (Auto quality would change with the cost), so only the cost moves
            Source sNo = anime; sNo.route = f2l; Source sLine = anime; sLine.route = f2lLine;
            const Choice cNo = Decide(ten, sNo, d4kVrr, base, {}), cLine = Decide(ten, sLine, d4kVrr, base, {});
            const double prior10 = 9 * kLineArtMs4k * Pix(3840, 2160) * base.card;   // the line-art prior at 10x for the 4K output (1.8 ms)
            check(RouteCountsLineArt(f2lLine) && !RouteCountsLineArt(f2l) && (cNo.holdFlags & 6u) == 6u && (cLine.holdFlags & 6u) == 6u && cLine.multiplier == 10 && cNo.multiplier == 10
                  && std::fabs(cLine.routeMs - RouteMeanMs(f2l)) < 1e-9 && std::fabs((cNo.predictedMs - cLine.predictedMs) - prior10) < 1e-6,
                  L"Decide, round 12b: line art measured in the route's compose: its prior is not added again (line art stays on)",
                  std::format(L"10x: {:.2f} ms with the prior, {:.2f} ms counted once (prior {:.2f}); route {:.2f}", cNo.predictedMs, cLine.predictedMs, prior10, cLine.routeMs));
            RouteCost noShare = f2lLine; noShare.composeShare = 0;   // the compose's part of the term not measured: the prior stays
            RouteCost noCompose = f2lLine; noCompose.composeMs = -1;
            Source sNs = anime; sNs.route = noShare; Source sNc = anime; sNc.route = noCompose;
            const Choice cNs = Decide(ten, sNs, d4kVrr, base, {}), cNc = Decide(ten, sNc, d4kVrr, base, {});
            check(!RouteCountsLineArt(noShare) && !RouteCountsLineArt(noCompose) && cNs.predictedMs > cLine.predictedMs + 0.5 && cNc.predictedMs > cLine.predictedMs + 0.5,
                  L"Decide, round 12b: the flag without a measured compose share keeps the line-art prior",
                  std::format(L"{:.2f} / {:.2f} ms against {:.2f}", cNs.predictedMs, cNc.predictedMs, cLine.predictedMs));
            for (const Display& disp : { d4k, d4kVrr }) {
                Settings lineOn12; lineOn12.lineArt = 1;   // P27: line art pinned on (off in Auto)
                const Choice aNo = Decide(lineOn12, sNo, disp, base, {}), aLine = Decide(lineOn12, sLine, disp, base, {});
                check(aLine.multiplier >= aNo.multiplier && (aLine.holdFlags & 6u) == 6u && (aNo.holdFlags & 6u) == 6u && aLine.predictedMs <= aLine.budgetMs,
                      std::wstring(L"Decide, round 12b, Auto ") + (disp.vrr ? L"240 Hz VRR" : L"240 Hz fixed") + L": counted once, never a lower multiplier; line art + sign hold stay",
                      std::format(L"{}x {:.1f} of {:.1f} ms (with the prior again: {}x {:.1f})", aLine.multiplier, aLine.predictedMs, aLine.budgetMs, aNo.multiplier, aNo.predictedMs));
            }
            // the flag travels with the counted term and stays for the arm: a higher reading from a window where the budget
            // shed line art (no composeLine) keeps it; the gate's disarm ends it
            using Ev = RouteWatch::Event;
            RouteWatch w;
            w.Observe(true, true, f2lLine, 0.0);
            const Ev c0 = w.Observe(true, true, f2lLine, kRouteShareWindowS);
            RouteCost shed = f2l; shed.repairShare = 0.9;   // higher, its window without line art
            const Ev g0 = w.Observe(true, true, shed, kRouteShareWindowS + 1);
            const bool kept = w.Term().lineInCompose && std::fabs(RouteMeanMs(w.Term()) - RouteMeanMs(shed)) < 1e-9;
            w.Observe(true, false, {}, kRouteShareWindowS + 2);
            const Ev r0 = w.Observe(true, true, f2l, kRouteShareWindowS + 3);
            w.Observe(true, true, f2l, 2 * kRouteShareWindowS + 3);
            // round 15a: an arm again in the same file starts with the earlier arm's term, its line-art flag with it; a new
            // file (Reset) starts without either
            const bool again = r0 == Ev::Counted && w.Remembered() && w.Term().lineInCompose && std::fabs(RouteMeanMs(w.Term()) - RouteMeanMs(shed)) < 1e-9;
            w.Reset();
            w.Observe(true, true, f2l, 100.0);
            w.Observe(true, true, f2l, 100.0 + kRouteShareWindowS);
            check(c0 == Ev::Counted && g0 == Ev::Grew && kept && again && w.Counted() && !w.Remembered() && !w.Term().lineInCompose,
                  L"route watch, round 12b + 15a: line art seen in this arm's compose stays with a higher term, and with the term an arm again in this file starts from; a new file starts without it");
        }
        // RouteWatch: when the term is counted and when it goes (the hosts' trigger for a prompt re-decide)
        {
            using Ev = RouteWatch::Event;
            RouteCost lo = f2w3; lo.repairShare = 0.30;   // the same route measuring less (a shot with fewer held parts)
            RouteWatch w;
            Ev e0 = w.Observe(true, false, {}, 0.0);
            Ev e1 = w.Observe(true, true, f2w3, 1.0);                 // armed: the shares still hold frames from before
            Ev e2 = w.Observe(true, true, f2w3, 1.0 + kRouteShareWindowS - 0.01);
            Ev e3 = w.Observe(true, true, f2w3, 1.0 + kRouteShareWindowS);
            check(e0 == Ev::None && e1 == Ev::None && e2 == Ev::None && e3 == Ev::Counted && std::fabs(RouteMeanMs(w.Term()) - f2Ms) < 1e-9,
                  L"route watch: counted once the route has been armed one share window (3 s) and is measured");
            RouteWatch nm;
            nm.Observe(true, true, {}, 0.0);
            check(nm.Observe(true, true, {}, 10.0) == Ev::None && !nm.Counted() && RouteMeanMs(nm.Term()) == 0.0, L"route watch: armed but nothing measured: nothing counted");
            // no flapping: while armed, wobbling measurements, reads during a reload (invalid) and a warm-up's
            // "not armed" read (invalid: the host never passes it) change neither the term nor the choice
            int events = 0; bool steady = true; int k0 = -1;
            const double t0 = 1.0 + kRouteShareWindowS;
            for (int i = 1; i <= 60; ++i) {
                const bool reload = i % 15 >= 12;   // three reads of every fifteen inside a reload
                const Ev e = w.Observe(!reload, reload ? false : true, i % 2 ? lo : f2w3, t0 + i);
                events += e != Ev::None;
                Source s = anime; s.route = w.Term();
                const int k = Decide({}, s, d4k, base, {}).multiplier;
                if (k0 < 0) k0 = k; else steady &= k == k0;
            }
            check(events == 0 && steady && w.Counted() && std::fabs(RouteMeanMs(w.Term()) - f2Ms) < 1e-9,
                  L"route watch: no flapping while armed (lower measurements and reload reads change nothing)", std::format(L"{} events, {}x throughout", events, k0));
            RouteCost hi = f2w3; hi.repairShare = 0.9;
            // round 12c: the reads right after a reload (t0 + 57..59 invalid) are held for one share window: the new graph's
            // shares refill first, so a higher reading at t0 + 61 changes nothing yet
            check(w.Observe(true, true, hi, t0 + 61) == Ev::None && std::fabs(RouteMeanMs(w.Term()) - f2Ms) < 1e-9,
                  L"route watch: a new graph's first share window after a reload is held (round 12c: its shares refill first)");
            check(w.Observe(true, true, hi, t0 + 60 + kRouteShareWindowS) == Ev::Grew && std::fabs(RouteMeanMs(w.Term()) - RouteMeanMs(hi)) < 1e-9, L"route watch: a higher measurement while armed raises the term (one Grew event, round 12)");
            {   // a host's Hold (mpv's warm reload reads no invalid read): the same hold
                RouteWatch h; h.Observe(true, true, f2w3, 0.0); h.Observe(true, true, f2w3, kRouteShareWindowS);
                h.Hold(10.0);
                check(h.Counted() && h.Observe(true, true, hi, 11.0) == Ev::None && h.Observe(true, true, hi, 10.0 + kRouteShareWindowS) == Ev::Grew,
                      L"route watch: Hold() after a host's rebuild holds the readings one share window, then a higher one is Grew");
            }
            check(w.Observe(false, false, {}, t0 + 62) == Ev::None && w.Counted(), L"route watch: an invalid read is never a disarm");
            const Ev g = w.Observe(true, false, {}, t0 + 63);
            check(g == Ev::Gone && !w.Counted() && RouteMeanMs(w.Term()) == 0.0 && w.Observe(true, false, {}, t0 + 64) == Ev::None, L"route watch: the gate's disarm: gone, once");
            // round 15a: the next arm in this file starts with the term this file measured (the higher one, hi): counted at
            // the arm, no share-window wait; its own lower reading after the window changes nothing (no step up and down)
            const Ev a1 = w.Observe(true, true, f2w3, t0 + 65), a2 = w.Observe(true, true, f2w3, t0 + 65 + kRouteShareWindowS);
            check(a1 == Ev::Counted && w.Remembered() && a2 == Ev::None && std::fabs(RouteMeanMs(w.Term()) - RouteMeanMs(hi)) < 1e-9,
                  L"route watch, round 15a: an arm again in the same file counts the term it measured before, at the arm");
            {   // a new file (Reset): the next arm counts after its own share window, as the first arm of a file
                RouteWatch nf = w; nf.Observe(true, false, {}, t0 + 70); nf.Reset();
                const Ev n1 = nf.Observe(true, true, f2w3, t0 + 71), n2 = nf.Observe(true, true, f2w3, t0 + 71 + kRouteShareWindowS);
                check(n1 == Ev::None && n2 == Ev::Counted && !nf.Remembered() && std::fabs(RouteMeanMs(nf.Term()) - f2Ms) < 1e-9,
                      L"route watch: a new file's first arm counts after its own share window (Reset forgets the last file's term)");
            }
            RouteWatch un; un.Observe(true, true, f2w3, 0.0);
            check(un.Observe(true, false, {}, 1.0) == Ev::None, L"route watch: a disarm before the term was counted needs no re-decide");
        }
        // Round 12: a term that grows after it was counted (mpcfix F2, window 4: counted at 2.1 ms and 10x kept; FG
        // admission quoted the route at 3.3 ms, the decide after the end of the stream used 4.1 ms and chose 5x; between,
        // 10x delivered 158.7 of 215.8 fps). The hosts' rule: decide again at once, apply only a lower multiplier.
        {
            using Ev = RouteWatch::Event;
            using Due = RouteSeen::Due;
            RouteCost r21; r21.testMs = 0.3; r21.repairMs = 3.0; r21.repairShare = 0.6;   // 0.3 + 3.0 x 60 % = 2.1 ms
            RouteCost r33 = r21; r33.repairShare = 1.0;                                    // 3.3 ms
            RouteCost r41 = r21; r41.repairMs = 3.8; r41.repairShare = 1.0;                // 4.1 ms
            RouteCost r19 = r21; r19.repairShare = 0.5333;                                 // 1.9 ms (a shot measuring less)
            check(std::fabs(RouteMeanMs(r21) - 2.1) < 1e-9 && std::fabs(RouteMeanMs(r33) - 3.3) < 1e-9 && std::fabs(RouteMeanMs(r41) - 4.1) < 1e-9,
                  L"route growth: the F2 terms (2.1, 3.3, 4.1 ms)");
            RouteWatch w; RouteSeen seen;
            // before Counted: rising readings inside the share window are no event (and change no generation)
            const Ev b0 = w.Observe(true, true, r21, 0.0), b1 = w.Observe(true, true, r33, 1.0), b2 = w.Observe(true, true, r41, 2.0);
            check(b0 == Ev::None && b1 == Ev::None && b2 == Ev::None && w.Generation() == 0 && seen.Check(w) == Due::None,
                  L"route growth: rising readings before the term is counted are no Grew");
            const Ev c0 = w.Observe(true, true, r21, kRouteShareWindowS);
            check(c0 == Ev::Counted && seen.Check(w) == Due::Switch, L"route growth: counted at 2.1 ms: the host's switch (round 10, as before)");
            seen.Take(w);
            check(seen.Check(w) == Due::None && std::fabs(seen.ms - 2.1) < 1e-9, L"route growth: the host settled: nothing due");
            const uint32_t g1 = w.Generation();
            const Ev l0 = w.Observe(true, true, r19, kRouteShareWindowS + 1), l1 = w.Observe(true, true, r21, kRouteShareWindowS + 2);
            check(l0 == Ev::None && l1 == Ev::None && w.Generation() == g1 && seen.Check(w) == Due::None && std::fabs(RouteMeanMs(w.Term()) - 2.1) < 1e-9,
                  L"route growth: a lower or equal reading is no event and nothing due");
            check(w.Observe(false, false, r41, kRouteShareWindowS + 3) == Ev::None && seen.Check(w) == Due::None, L"route growth: a read that is not of the running full graph changes nothing");
            check(w.Observe(true, true, r33, kRouteShareWindowS + 4) == Ev::None, L"route growth: the share window after that read is held (round 12c)");
            const Ev u0 = w.Observe(true, true, r33, kRouteShareWindowS + 4 + kRouteShareWindowS);
            check(u0 == Ev::Grew && seen.Check(w) == Due::Grew && std::fabs(RouteMeanMs(w.Term()) - 3.3) < 1e-9, L"route growth: 2.1 -> 3.3 ms after Counted: Grew, the host's growth re-decide is due");
            const Ev u1 = w.Observe(true, true, r41, kRouteShareWindowS + 5 + kRouteShareWindowS);
            check(u1 == Ev::Grew && seen.Check(w) == Due::Grew && std::fabs(RouteMeanMs(w.Term()) - 4.1) < 1e-9,
                  L"route growth: two rises before the host settled (a re-decide waiting): still due, with the higher term");
            seen.Take(w);
            check(seen.Check(w) == Due::None && std::fabs(seen.ms - 4.1) < 1e-9 && w.Observe(true, true, r33, kRouteShareWindowS + 6 + kRouteShareWindowS) == Ev::None,
                  L"route growth: settled at 4.1 ms; 3.3 again is no event (the term is a sticky maximum)");
            const RouteSeen before = seen;
            check(w.Observe(true, false, {}, kRouteShareWindowS + 7 + kRouteShareWindowS) == Ev::Gone && seen.Check(w) == Due::Gone && RouteMeanMs(w.Term()) == 0.0,
                  L"route growth, round 15a: Gone stops counting the term; the host's due is Gone (the running choice stays, nothing applies at once)");
            seen.Take(w);
            // gone and counted again before the host read it: the generation still tells the host to decide again
            RouteWatch w2 = w; const RouteSeen stale = before;
            w2.Observe(true, true, r21, 100.0); w2.Observe(true, true, r21, 100.0 + kRouteShareWindowS);
            check(w2.Counted() && stale.Check(w2) == Due::Grew && seen.Check(w2) == Due::Switch,
                  L"route growth: gone and counted again between two host reads: a re-decide is still due");
            RouteWatch w3 = w2; const uint32_t g3 = w3.Generation(); w3.Reset();
            check(w3.Generation() != g3 && !w3.Counted(), L"route growth: a host's Reset of a counted term (a new file) is a new generation");
            // the apply rule
            check(RouteGrowthApplies(10, 5) && !RouteGrowthApplies(10, 10) && !RouteGrowthApplies(5, 6) && RouteGrowthApplies(2, 1),
                  L"route growth: applied only when the multiplier is lower than the one running");
            {   // round 12b: the same multiplier and method with a lower frame generation quality also applies; VSR alone does not
                Choice r; r.multiplier = 5; r.fgMethod = FgMethod::Vfg; r.fgQuality = 2; r.srLevel = 4;
                Choice q1 = r; q1.fgQuality = 1; Choice up = r; up.fgQuality = 2; Choice sr = r; sr.srLevel = 2; Choice lo = r; lo.multiplier = 4; lo.fgQuality = 2;
                Choice other = r; other.fgMethod = FgMethod::PushFlow; other.fgQuality = 1;
                Choice d0 = r; d0.fgMethod = FgMethod::Dlssg; d0.fgQuality = 0; Choice dl = d0; dl.fgQuality = kDlssgLiteQ;
                Choice pf = r; pf.fgMethod = FgMethod::PushFlow; pf.fgQuality = 2; Choice pf0 = pf; pf0.fgQuality = 0;
                check(RouteGrowthApplies(r, q1) && !RouteGrowthApplies(q1, r) && !RouteGrowthApplies(r, up) && !RouteGrowthApplies(r, sr) && RouteGrowthApplies(r, lo)
                      && !RouteGrowthApplies(r, other) && RouteGrowthApplies(d0, dl) && !RouteGrowthApplies(dl, d0) && RouteGrowthApplies(pf, pf0),
                      L"route growth: a lower FG quality at the same multiplier and method also applies (VFG, PushFlow, DLSS-G -> FG Lite); a VSR change alone, a higher quality or another method does not");
            }
            // Decide with the F2 terms, at the fixed 240 Hz and with VRR, on the priors and on a GPU twice as fast: the
            // 4.1 ms term never asks for more, and where it asks for less the host applies it
            for (const Display& disp : { d4k, d4kVrr })
                for (const double card : { 1.0, 0.5 }) {
                    const std::wstring dn = std::format(L"{} card {:.1f}", disp.vrr ? L"240 Hz VRR" : L"240 Hz fixed", card);
                    Costs costs{}; costs.card = card;
                    Source s21 = anime; s21.route = r21; Source s41 = anime; s41.route = r41;
                    const Choice k21 = Decide({}, s21, disp, costs, {}), k41 = Decide({}, s41, disp, costs, {});
                    check(k41.multiplier <= k21.multiplier && k41.predictedMs <= k41.budgetMs && std::fabs(k41.routeMs - 4.1) < 1e-9,
                          L"route growth, Decide F2 " + dn + L": 4.1 ms never more than 2.1 ms, and it fits",
                          std::format(L"2.1 ms: {}x VSR L{} {:.1f} of {:.1f} ms; 4.1 ms: {}x VSR L{} {:.1f} of {:.1f} ms [{}]", k21.multiplier, k21.srLevel, k21.predictedMs, k21.budgetMs,
                                      k41.multiplier, k41.srLevel, k41.predictedMs, k41.budgetMs, k41.stoppedAt));
                    // the host: running the 2.1 ms choice, the term grows to 4.1 ms
                    const bool applied = RouteGrowthApplies(uint32_t(k21.multiplier), uint32_t(k41.multiplier));
                    check(applied == (k41.multiplier < k21.multiplier), L"route growth, host F2 " + dn + L": the step-down applies exactly when the multiplier is lower",
                          std::format(L"{}x -> {}x: {}", k21.multiplier, k41.multiplier, applied ? L"applied" : L"the choice stays"));
                    // a creeping term (2.1 -> 4.1 ms in 0.05 ms steps): each applied re-decide lowers the multiplier, so
                    // there are at most as many reloads as multipliers below the start; the end is no higher than at 4.1 ms
                    uint32_t running = uint32_t(k21.multiplier); int reloads = 0; bool down = true;
                    for (int i = 1; i <= 40; ++i) {
                        Source si = anime; si.route = r21; si.route.repairMs = (2.1 + 0.05 * i - 0.3) / 0.6;
                        const uint32_t k = uint32_t(Decide({}, si, disp, costs, {}).multiplier);
                        if (RouteGrowthApplies(running, k)) { down &= k < running; running = k; ++reloads; }
                    }
                    check(down && reloads <= int(k21.multiplier) - 1 && running <= uint32_t(k41.multiplier),
                          L"route growth, host F2 " + dn + L": a creeping term: only step-downs, finitely many",
                          std::format(L"{} reload(s), {}x -> {}x", reloads, k21.multiplier, running));
                    // a fixed Smoother stays the user's: no step-down
                    Settings ten; ten.smoother = 10;
                    check(!RouteGrowthApplies(uint32_t(Decide(ten, s21, disp, costs, {}).multiplier), uint32_t(Decide(ten, s41, disp, costs, {}).multiplier)),
                          L"route growth, host F2 " + dn + L": a fixed Smoother (10x) is not stepped down");
                }
            // the F2 case itself: a GPU speed at which 10x fits with the 2.1 ms term at the fixed 240 Hz but not with 4.1 ms
            bool found = false; double at = 0; int k21m = 0, k41m = 0;
            for (int pc = 30; pc <= 100 && !found; ++pc) {
                Costs costs{}; costs.card = pc / 100.0;
                Source s21 = anime; s21.route = r21; Source s41 = anime; s41.route = r41;
                const int a = Decide(LadderMed(), s21, d4k, costs, {}).multiplier, b = Decide(LadderMed(), s41, d4k, costs, {}).multiplier;
                if (a == 10 && b < 10) { found = true; at = costs.card; k21m = a; k41m = b; }
            }
            check(found && RouteGrowthApplies(uint32_t(k21m), uint32_t(k41m)),
                  L"route growth, F2 at the fixed 240 Hz: 10x with 2.1 ms, lower with 4.1 ms: the host steps down",
                  found ? std::format(L"prior factor {:.2f}: {}x -> {}x", at, k21m, k41m) : std::wstring(L"no such GPU speed found"));
        }
        // Round 15a: the route readings of the user's 29.97 anime (1080p, x8 at 240 Hz G-SYNC), one per Auto tick as the
        // filter logged them (the route's measured term per source frame: test, repair x share, hold compose x share), through
        // RouteWatch and the hosts' rule (Switch: apply Decide's choice; Grew: apply only a frame generation step-down;
        // Gone: nothing at once). Before: the disarm at 05:43:06 stepped 5x -> 6x and the arm again 10 s later counted 2.4 ms
        // afresh (its growth would have stepped down again). Now: the disarm keeps the choice and the arm again counts the
        // 5.3 ms this file measured: no step up and back down.
        {
            using Ev = RouteWatch::Event;
            using Due = RouteSeen::Due;
            auto rc = [](double test, double rep, double repShare, double comp, double compShare) {
                RouteCost r; r.testMs = test; r.repairMs = rep; r.repairShare = repShare; r.composeMs = comp; r.composeShare = compShare; r.lineInCompose = comp > 0; return r;
            };
            struct Read { double t; bool armed; RouteCost c; };
            // seconds from the file's open (05:42:00); the reloads' read gaps are left out (the live path has none)
            const std::vector<Read> reads = {
                { 14.9, true, rc(0.15, 0.0, 0.0, 0.0, 0.0) }, { 18.0, true, rc(0.15, 0.0, 0.0, 0.0, 0.0) },
                { 21.0, true, rc(0.15, 0.03, 0.73, 0.80, 0.74) }, { 22.1, true, rc(0.15, 0.03, 0.73, 0.77, 1.0) }, { 25.2, true, rc(0.15, 0.02, 0.34, 0.82, 1.0) },
                { 32.3, true, rc(0.15, 0.28, 0.59, 0.79, 1.0) }, { 33.4, true, rc(0.15, 2.33, 0.67, 0.76, 1.0) }, { 59.1, true, rc(0.15, 3.29, 0.55, 0.85, 0.99) },
                { 60.1, true, rc(0.15, 5.05, 0.70, 0.85, 1.0) }, { 61.1, true, rc(0.15, 5.09, 0.80, 0.84, 1.0) }, { 62.1, true, rc(0.15, 5.00, 0.90, 0.66, 1.0) },
                { 66.3, false, {} }, { 73.3, true, rc(0.15, 0.0, 0.0, 0.0, 0.0) }, { 76.6, true, rc(0.15, 2.52, 0.63, 0.66, 1.0) },
                { 77.6, true, rc(0.15, 2.77, 0.80, 0.65, 1.0) }, { 78.6, true, rc(0.15, 2.77, 0.86, 0.66, 1.0) }, { 79.6, true, rc(0.15, 4.82, 0.80, 0.67, 1.0) } };
            Source pk{ 1920, 1080, 29.97, false, 0.066 }; pk.contentClass = 1; pk.contentConf = 0.87f;
            for (const double card : { 0.5, 1.0, 1.2, 1.4, 1.6 }) {
                Costs costs{}; costs.card = card;
                RouteWatch w; RouteSeen seen;
                Source s0 = pk; const Choice open = Decide(Ladder(), s0, d4kVrr, costs, {});
                int running = open.multiplier, changes = 0, ups = 0, atDisarm = 0, beforeDisarm = 0, afterArm = 0;
                bool disarmKept = true, armCovered = false;
                for (const Read& r : reads) {
                    const Ev e = w.Observe(true, r.armed, r.c, r.t);
                    const Due due = seen.Check(w);
                    if (due == Due::None) continue;
                    Source s = pk; s.route = w.Term();
                    const int k = Decide(Ladder(), s, d4kVrr, costs, {}).multiplier;
                    if (due == Due::Gone) { beforeDisarm = running; atDisarm = running; seen.Take(w); continue; }   // the hosts: nothing applies
                    if (e == Ev::Counted && w.Remembered()) armCovered = w.Remembered() && RouteMeanMs(w.Term()) >= 5.3 - 1e-9;
                    const bool apply = due == Due::Switch ? k != running : RouteGrowthApplies(uint32_t(running), uint32_t(k));
                    if (apply) { ups += k > running; ++changes; running = k; }
                    seen.Take(w);
                    if (beforeDisarm && !afterArm && e == Ev::Counted) afterArm = running;
                }
                disarmKept = atDisarm == beforeDisarm && beforeDisarm > 0;
                check(armCovered && disarmKept && afterArm == beforeDisarm && running == beforeDisarm && ups == 0,
                      std::format(L"route, round 15a, the user's 29.97 anime replayed (card {:.2f}): the disarm keeps the choice, the arm again counts the 5.3 ms measured, no step up", card),
                      std::format(L"open {}x, {} change(s), {} up; before the disarm {}x, after the arm again {}x, end {}x", open.multiplier, changes, ups, beforeDisarm, afterArm, running));
            }
        }
        // AdmissionBad: the rules as AdmissionTick had them
        {
            const AdmWin two[2] = { { 10, 5 }, { 10, 5 } }, one[2] = { { 10, 5 }, { 20, 0 } };
            check(AdmissionBad(two, 2, 1, false) && !AdmissionBad(one, 2, 1, false) && AdmissionBad(one, 2, 1, true), L"admission: two windows > 25 % late step down; one only while a step up is probed");
            const AdmWin four[4] = { { 20, 30 }, { 53, 0 }, { 53, 0 }, { 53, 0 } };   // 30 of 209 late: one bad window, 14 % over four
            check(AdmissionBad(four, 4, 0, false) && !AdmissionBad(four, 4, 1, false), L"admission: > 12 % late over four windows steps down from full groups only");
            // P492: the level sent for the ladder's wanted level (rung 2 = level 3 only with the VFG fast model loaded)
            check(LadderLevelSent(3, true) == 3, L"ladder (P492): rung 2 on a VFG graph with the fast model loaded sends level 3");
            check(LadderLevelSent(3, false) == 0, L"ladder (P492): rung 2 without the fast model (VPL, other routes, VFG Low, old core) sends 0 (skipped)");
            check(LadderLevelSent(0, true) == 0 && LadderLevelSent(1, true) == 1 && LadderLevelSent(2, true) == 2 && LadderLevelSent(0, false) == 0
                  && LadderLevelSent(1, false) == 1 && LadderLevelSent(2, false) == 2, L"ladder (P492): levels 0..2 are sent as wanted on every route");
            // P497: the ladder state machine (LadderDown / LadderUp / LadderRung2Up), replayed window by window like the tick:
            // a confirmed bad window steps down; clean windows count; level > 0 steps up after 4 clean; rung 2 -> normal
            // after 16 clean and 2 s since the last change. Returns the sent level per window.
            auto ladderReplay = [&](const std::vector<int>& bad, bool avail, bool oldPath) {
                std::vector<int> sent; int level = 0, good = 0; bool r2 = false; double lastChangeMs = -1e9;
                for (size_t i = 0; i < bad.size(); ++i) {
                    const double t = 250.0 * double(i);
                    if (bad[i] && level < 2) {
                        if (oldPath) ++level;
                        else { const LadderState s = LadderDown(level, r2, avail); if (s.rung2On != r2) lastChangeMs = t; level = s.level == level ? level : s.level; r2 = s.rung2On; }
                        good = 0;
                    } else if (!bad[i]) {
                        ++good;
                        if (!oldPath && level == 0 && LadderRung2Up(r2, good, t - lastChangeMs)) { r2 = false; lastChangeMs = t; good = 0; }
                        else if (level > 0 && good >= 4) {
                            if (oldPath) --level;
                            else { const LadderState s = LadderUp(level, avail); if (s.rung2On != r2) lastChangeMs = t; level = s.level; r2 = s.rung2On; }
                            good = 0;
                        }
                    } else good = 0;
                    sent.push_back(LadderLevelSent(LadderWanted(level, r2), avail));
                }
                return sent;
            };
            // the replay: P450's pattern (sustained ~27 % late: a confirmed bad window every other window for 3 s), then
            // 8 s clean, then a second 1 s burst and 6 s clean
            std::vector<int> seq;
            for (int i = 0; i < 12; ++i) seq.push_back(i % 2);
            for (int i = 0; i < 32; ++i) seq.push_back(0);
            for (int i = 0; i < 4; ++i) seq.push_back(1);
            for (int i = 0; i < 24; ++i) seq.push_back(0);
            const std::vector<int> oldSent = ladderReplay(seq, false, true), newOff = ladderReplay(seq, false, false), newOn = ladderReplay(seq, true, false);
            check(oldSent == newOff, L"ladder (P497): without rung 2 (VPL, no model, older core) every decision equals the old 0 -> 1 -> 2 path");
            int firstDown = -1, firstFg = -1, r2Wins = 0;
            for (size_t i = 0; i < newOn.size(); ++i) {
                if (firstDown < 0 && newOn[i] != 0) firstDown = int(i);
                if (firstFg < 0 && (newOn[i] == 1 || newOn[i] == 2)) firstFg = int(i);
                r2Wins += newOn[i] == 3;
            }
            check(firstDown >= 0 && newOn[size_t(firstDown)] == 3 && firstFg > firstDown, L"ladder (P497): with rung 2 the first step down is rung 2 (level 3, rate held); the FG step-down comes later",
                  std::format(L"first step at window {} (sent {}), first FG step-down at window {}", firstDown, firstDown >= 0 ? newOn[size_t(firstDown)] : -1, firstFg));
            {   // every FG step-down (0 -> 1) passes through rung 2 first, and no window jumps 0 -> 1 directly
                bool direct = false;
                for (size_t i = 1; i < newOn.size(); ++i) direct |= newOn[i - 1] == 0 && newOn[i] == 1;
                check(!direct, L"ladder (P497): never from full groups on the normal model straight to the 2X midpoints while rung 2 is available");
            }
            {   // rung 2 -> normal only after 16 clean windows (4 s): count the clean run before each 3 -> 0
                bool early = false; int clean = 0;
                for (size_t i = 1; i < newOn.size(); ++i) { clean = seq[i] ? 0 : clean + 1; early |= newOn[i - 1] == 3 && newOn[i] == 0 && clean < kRung2UpCleanWins; }
                check(!early && newOn.back() == 0 && r2Wins > 0, L"ladder (P497): rung 2 back to the normal model only after 4 s clean; the replay ends on full groups", std::format(L"{} window(s) on rung 2", r2Wins));
            }
            check(LadderLevelSent(LadderWanted(0, true), false) == 0, L"ladder (P497): rung 2 on but the model gone (swap, older core) sends 0, never a step-down");
            check(LadderDown(1, false, true).level == 2 && !LadderDown(1, false, true).rung2On && LadderUp(2, true).level == 1 && !LadderUp(2, true).rung2On,
                  L"ladder (P497): levels 1 <-> 2 unchanged with rung 2 available");
            // P498 (a): rung 2's 30 s probe: a stream with one late window every 2 s (never 16 clean in a row) leaves the
            // fast model after 30 s (>= 4 clean), as levels 1/2 do; without the probe it would stay for good
            {
                int good = 0; double lastProbe = 0.0, exitMs = -1.0, exitOldMs = -1.0;
                for (int i = 1; i <= 400 && exitMs < 0; ++i) {
                    const double t = 250.0 * i;
                    good = (i % 8 == 0) ? 0 : good + 1;
                    if (exitOldMs < 0 && LadderRung2Up(true, good, t)) exitOldMs = t;
                    if (LadderRung2Up(true, good, t, t - lastProbe)) exitMs = t;
                }
                check(exitMs >= kRung2ProbeMs && exitMs <= kRung2ProbeMs + 2000.0 && exitOldMs < 0, L"ladder (P498 a): sparse late frames leave rung 2 by the 30 s probe (>= 4 clean), never before 30 s",
                      std::format(L"exit at {:.0f} ms (16-clean rule alone: {})", exitMs, exitOldMs < 0 ? L"never" : L"exits"));
                check(!LadderRung2Up(true, 3, 1e9, 1e9) && !LadderRung2Up(true, 15, 1e9, 29999.0) && LadderRung2Up(true, 16, 2000.0, 0.0) && !LadderRung2Up(false, 99, 1e9, 1e9),
                      L"ladder (P498 a): the probe needs 4 clean windows and 30 s; 16 clean + 2 s still returns; never when rung 2 is off");
            }
            // P498 (b): a playback-rate change over budget takes rung 2 first where available; otherwise the old cost-sized step
            check(RateChangeTakesRung2(0, false, true) && !RateChangeTakesRung2(0, true, true) && !RateChangeTakesRung2(1, false, true) && !RateChangeTakesRung2(0, false, false),
                  L"ladder (P498 b): the rate-change step goes through rung 2 only from the normal model with the fast model loaded");
            // P498 (f): the catastrophic backstop steps the FG level at once (rung 2 off), never a rung-2 try first
            check(LadderDownBackstop(0).level == 1 && !LadderDownBackstop(0).rung2On && LadderDownBackstop(1).level == 2 && LadderDownBackstop(2).level == 2,
                  L"ladder (P498 f): the catastrophic backstop takes the FG step at once");
            // P501: Auto holds an upgrade while rung 2 is on; identity: rung 2 off never holds; inputs and downgrades never held
            check(AutoUpgradeHeld(true, false, true) && !AutoUpgradeHeld(true, false, false) && !AutoUpgradeHeld(false, false, false) && !AutoUpgradeHeld(true, true, false)
                  && !AutoUpgradeHeld(true, true, true) && !AutoUpgradeHeld(false, false, true) && !AutoUpgradeHeld(false, true, true),
                  L"ladder (P501): no Auto upgrade while rung 2 carries the load; rung 2 off = the old path; input changes and step-downs apply");
            // P504 TEST ONLY: the late-load knob (PUSHMPC_TEST_LATE_LOAD); parse + identity + window + rung 2 + persist
            {
                const LateLoadCfg off = LateLoadFromEnv(nullptr), k = LateLoadFromEnv("12:10:20"), kp = LateLoadFromEnv("12:10:20:persist");
                bool badOff = false;
                for (const char* e : { "", "x", "12:10", "12:10:0", "12:0:20", "12:10:101", "-1:10:20", "12:10:20:x", "12:10:20:", "12:10:20 ", "12:10:20:persistx", "1e3:10:20" })
                    badOff |= LateLoadFromEnv(e).on;
                check(!off.on && !badOff && k.on && !k.persist && k.startMs == 12000.0 && k.durMs == 10000.0 && k.pct == 20 && kp.on && kp.persist,
                      L"late-load knob (P504): unset / invalid strings are off; 12:10:20 and 12:10:20:persist parse");
                bool ident = true;
                for (uint64_t late : { 0ull, 3ull, 30ull }) for (double ms : { -1.0, 0.0, 12000.0, 15000.0, 1e9 }) for (bool r2 : { false, true })
                    ident &= TestLateInject(late, 30, ms, off, r2) == late;
                check(ident, L"late-load knob (P504): off = identity (any late count, time, rung 2)");
                check(TestLateInject(0, 30, 12000.0, k, false) == 6 && TestLateInject(0, 31, 21999.0, k, false) == 6 && TestLateInject(9, 30, 15000.0, k, false) == 9
                      && TestLateInject(0, 52, 15000.0, k, false) == 10,
                      L"late-load knob (P504, P508 floor): inside the window the count is raised to floor(gen x pct / 100), a higher real count kept");
                {   // P508: rounded down: small windows (2X midpoints: ~6-8 generated per window) never exceed pct (never above 25 % at 20 %)
                    bool smallOk = true;
                    for (uint64_t g = 1; g <= 60; ++g) { const uint64_t l2 = TestLateInject(0, g, 15000.0, k, false); smallOk &= l2 * 100 <= g * 20; }
                    for (uint64_t g = 5; g <= 9; ++g) smallOk &= TestLateInject(0, g, 15000.0, k, false) * 4 <= g;
                    check(smallOk, L"late-load knob (P508): rounded down: gen 1..60 at 20 % never above 20 %; gen 5..9 never above 25 %");
                }
                check(TestLateInject(0, 30, 11999.0, k, false) == 0 && TestLateInject(0, 30, 22000.0, k, false) == 0 && TestLateInject(2, 30, -1.0, k, false) == 2,
                      L"late-load knob (P504): before the window, after it and before the first frame = identity");
                check(TestLateInject(1, 30, 15000.0, k, true) == 1 && TestLateInject(0, 30, 15000.0, kp, true) == 6 && TestLateInject(0, 30, 15000.0, kp, false) == 6,
                      L"late-load knob (P504): on rung 2 = identity without persist; persist raises on rung 2 too");
                // P508 flip damping helpers
                check(Rung2UpCleanWinsFor(0) == 16 && Rung2UpCleanWinsFor(1) == 64 && Rung2UpCleanWinsFor(2) == 120 && Rung2UpCleanWinsFor(8) == 120
                      && Rung2UpCleanWinsFor(1, 2) == 32 && Rung2UpCleanWinsFor(2, 2) == 64 && Rung2UpCleanWinsFor(3, 2) == 120,
                      L"flip damping (P508): clean time to return from rung 2: 4 s, 16 s, then capped at 30 s (factor 2: 4, 8, 16, 30 s)");
                check(Rung2RetripsAfterEntry(0, -1.0) == 0 && Rung2RetripsAfterEntry(3, -1.0) == 0 && Rung2RetripsAfterEntry(0, 1000.0) == 1 && Rung2RetripsAfterEntry(1, 29999.0) == 2
                      && Rung2RetripsAfterEntry(5, 30000.0) == 0 && Rung2RetripsAfterEntry(kRung2RetripsCap, 10.0) == kRung2RetripsCap
                      && LadderRung2Up(true, 16, 1e9, 0.0) == LadderRung2Up(true, 16, 1e9, 0.0, 16) && !LadderRung2Up(true, 63, 1e9, 0.0, 64) && LadderRung2Up(true, 64, 1e9, 0.0, 64)
                      && LadderRung2Up(true, 4, 1e9, 30000.0, 120),
                      L"flip damping (P508): a re-entry within 30 s of a return counts (capped), later or never returned = reset; the 30 s probe still returns");
                // P511: rate-change and level 1 -> rung 2 entries never increment and never reuse a count older than 30 s
                check(Rung2RetripsAtOtherEntry(0, -1.0) == 0 && Rung2RetripsAtOtherEntry(3, -1.0) == 0 && Rung2RetripsAtOtherEntry(2, 29999.0) == 2
                      && Rung2RetripsAtOtherEntry(2, 30000.0) == 0 && Rung2RetripsAtOtherEntry(5, 60000.0) == 0 && Rung2RetripsAtOtherEntry(0, 1000.0) == 0
                      && Rung2RetripsAtOtherEntry(kRung2RetripsCap, 10.0) == kRung2RetripsCap,
                      L"flip damping (P511): a rung-2 entry by a rate change or the level 1 -> rung 2 step up: never counts as a re-trip; a count from a return >= 30 s ago (or none) resets");
                check(Rung2UpCleanWinsFor(Rung2RetripsAtOtherEntry(2, 60000.0)) == 16 && Rung2UpCleanWinsFor(2) == 120 && Rung2UpCleanWinsFor(Rung2RetripsAtOtherEntry(1, 5000.0)) == 64,
                      L"flip damping (P511): a stale count (2 re-trips, last return 60 s ago) needs 4 s clean again, not 30 s; a fresh one (5 s ago) keeps 16 s",
                      std::format(L"stale: {} windows (old code {}); fresh: {}", Rung2UpCleanWinsFor(Rung2RetripsAtOtherEntry(2, 60000.0)), Rung2UpCleanWinsFor(2), Rung2UpCleanWinsFor(Rung2RetripsAtOtherEntry(1, 5000.0))));
                // the cycle the knob drives, replayed in AdmissionTick's order (grace 2 after a step down, backoff doubling,
                // hold-until, AdmissionBad, LadderDown, 16-clean / 30 s probe exit, level > 0 up after 4 clean with the cost fitting).
                // P508: generated frames per window by level (r11-02: 8510 generated / 40.6 s): 52 at full groups and on rung 2,
                // gen1 at 2X midpoints, 0 at level 2; damp = the flip damping factor (0 = the old rule). Returns the level sent per window.
                auto knobReplay = [&](const LateLoadCfg& c, bool avail, int damp = kRung2DampFactor, int nWins = 240, uint64_t gen1 = 7) {
                    std::vector<int> sent; int level = 0, good = 0, histN = 0, grace = 2, changes = 0, retrips = 0; bool r2 = false;
                    AdmWin hist[4] = {}; double backoff = 1.0, lastUp = -1e9, lastDown = -1e9, lastProbe = 0.0, holdUntil = 0.0, r2Change = -1.0, r2Return = -1.0;
                    for (int i = 0; i < nWins; ++i) {
                        const double t = 250.0 * i;
                        const uint64_t gen = level == 0 ? 52 : level == 1 ? gen1 : 0;
                        const uint64_t late = TestLateInject(0, gen, t, c, r2), pres = gen - late;
                        auto record = [&] { sent.push_back(LadderLevelSent(LadderWanted(level, r2), avail)); };
                        if (grace > 0) { --grace; if (!GraceSevere(pres, late)) { histN = 0; good = 0; record(); continue; } }
                        for (int j = 3; j > 0; --j) hist[j] = hist[j - 1];
                        hist[0] = { uint32_t(pres), uint32_t(late) }; histN = std::min(4, histN + 1);
                        const bool probing = changes && level < 2 && t - lastUp < 1500.0 && lastUp > lastDown;
                        const bool bad = AdmissionBad(hist, histN, level, probing);
                        good = late == 0 ? good + 1 : 0;
                        if (t - lastUp > 15000.0) backoff = 1.0;
                        const int need = damp ? Rung2UpCleanWinsFor(retrips, damp) : kRung2UpCleanWins;
                        if (bad && level < 2) {
                            if (changes && t - lastUp < 3000.0) backoff = std::min(30.0, std::max(2.0, backoff * 2.0));
                            const LadderState s = LadderDown(level, r2, avail);
                            if (s.rung2On != r2) r2Change = t;
                            if (s.rung2On && !r2 && s.level == level && level == 0) retrips = Rung2RetripsAfterEntry(retrips, r2Return >= 0 ? t - r2Return : -1.0);
                            level = s.level; r2 = s.rung2On; histN = 0; good = 0; grace = 2; lastDown = t; holdUntil = t + 1000.0 * backoff; lastProbe = t; ++changes;
                        } else if (level == 0 && t >= holdUntil && LadderRung2Up(r2, good, r2Change >= 0 ? t - r2Change : 1e9, t - lastProbe, need)) {
                            r2 = false; r2Change = t; r2Return = t; good = 0; histN = 0; grace = 0; lastUp = t; lastProbe = t; ++changes;
                        } else if (level > 0 && good >= 4 && t >= holdUntil) {
                            const LadderState s = LadderUp(level, avail);
                            if (s.rung2On && !r2) retrips = Rung2RetripsAtOtherEntry(retrips, r2Return >= 0 ? t - r2Return : -1.0);   // P511
                            if (s.rung2On != r2) r2Change = t;
                            r2 = s.rung2On; --level; good = 0; histN = 0; grace = 0; lastUp = t; lastProbe = t; ++changes;
                        }
                        record();
                    }
                    return sent;
                };
                auto flips = [](const std::vector<int>& v, int from, int to) { int n = 0; for (int i = std::max(1, from); i < to && i < int(v.size()); ++i) n += v[size_t(i)] != v[size_t(i) - 1]; return n; };
                auto firstAt = [](const std::vector<int>& v, int lvl) { for (size_t i = 0; i < v.size(); ++i) if (v[i] == lvl) return int(i); return -1; };
                auto lastNonZero = [](const std::vector<int>& v) { int l = -1; for (size_t i = 0; i < v.size(); ++i) if (v[i]) l = int(i); return l; };
                auto returns = [](const std::vector<int>& v) { std::vector<int> r; for (size_t i = 1; i < v.size(); ++i) if (v[i - 1] == 3 && v[i] == 0) r.push_back(int(i)); return r; };
                auto retStr = [](const std::vector<int>& r) { std::wstring s; for (int x : r) s += std::format(L"{:.2f} ", x * 0.25); return s; };
                const std::vector<int> fOff = knobReplay(off, true), fOn = knobReplay(k, true), fPer = knobReplay(kp, true), nOn = knobReplay(k, false);
                const std::vector<int> fOnOld = knobReplay(k, true, 0);
                const bool offFlat = lastNonZero(fOff) < 0 && lastNonZero(knobReplay(off, false)) < 0;
                bool fgStep = false; for (int v : fOn) fgStep |= v == 1 || v == 2;
                const int win10 = flips(fOn, 48, 88), total = flips(fOn, 0, 240), r2First = firstAt(fOn, 3), endOn = lastNonZero(fOn);
                check(offFlat, L"late-load knob (P504): off -> the replay never leaves the normal model (identity)");
                // load end = 22.0 s (window 88); bound: within 4.5 s of the end where the needed clean time allows, else <= 31 s (probe)
                check(r2First >= 48 && r2First < 88 && !fgStep && endOn >= 0 && endOn < 88 + 4 * 31 && fOn.back() == 0,
                      L"late-load knob (P504/P508): 12:10:20 with the fast model: rung 2 inside the window, no FG step, back on the normal model after the window",
                      std::format(L"52 per window; first rung 2 at {:.2f} s; flips (normal<->rung 2) in the 10 s window: {} (old rule {}), whole run {} (old {}); returns at {}(old {}); last rung-2 window {:.2f} s (old {:.2f} s), load ended 22.00 s",
                          r2First * 0.25, win10, flips(fOnOld, 48, 88), total, flips(fOnOld, 0, 240), retStr(returns(fOn)), retStr(returns(fOnOld)), endOn * 0.25, lastNonZero(fOnOld) * 0.25));
                // P508 identity: a rung-2 visit with no re-trip (short load) = the old rule window by window; persist and NOFAST too
                const LateLoadCfg k3 = LateLoadFromEnv("12:3:20");
                const std::vector<int> i3 = knobReplay(k3, true), i3Old = knobReplay(k3, true, 0);
                check(firstAt(i3, 3) >= 0 && i3 == i3Old && knobReplay(kp, true, 0) == fPer && knobReplay(k, false, 0) == nOn && knobReplay(off, true, 0) == fOff,
                      L"flip damping (P508): identity when nothing re-trips (12:3:20 visits rung 2 once), persist and NOFAST unchanged",
                      std::format(L"12:3:20 rung 2 at {:.2f} s, back at {}", firstAt(i3, 3) * 0.25, retStr(returns(i3))));
                // P508 steady load the fast model absorbs (12:100:20, 120 s): after the first return, at most one return in any 30 s
                {
                    const LateLoadCfg ks = LateLoadFromEnv("12:100:20");
                    const std::vector<int> sNew = knobReplay(ks, true, kRung2DampFactor, 480), sOld = knobReplay(ks, true, 0, 480), s2 = knobReplay(ks, true, 2, 480);
                    auto worst30 = [](const std::vector<int>& r) { int w = 0; for (size_t i = 1; i < r.size(); ++i) { int n = 0; for (size_t j = i; j < r.size(); ++j) n += r[j] - r[i] < 120; w = std::max(w, n); } return w; };
                    const std::vector<int> rn = returns(sNew), ro = returns(sOld), r2v = returns(s2);
                    bool stepS = false; for (int v : sNew) stepS |= v == 1 || v == 2;
                    check(rn.size() >= 4 && worst30(rn) <= 1 && !stepS,
                          L"flip damping (P508): a steady load the fast model absorbs: after the first return, at most 1 return per 30 s (>= 3 returns seen), no FG step",
                          std::format(L"120 s: returns new {} at {}(transitions {}); old rule {} at {}(transitions {}); factor 2: {} at {}(worst 30 s after the first: {})",
                              rn.size(), retStr(rn), flips(sNew, 0, 480), ro.size(), retStr(ro), flips(sOld, 0, 480), r2v.size(), retStr(r2v), worst30(r2v)));
                    // P613 (P607 carried 2): time to the swap from the REAL replay trace: live(t) = the level sent at window 4t is rung 2 or an FG
                    // step (the filter's liveOn), 1 s ticks into LiveRungAccum + Rung2SwapLatch (no swap open); oldRule = zeroed whenever off
                    auto swapAt = [](const std::vector<int>& tr, bool oldRule) {
                        LiveAccum acc; bool latched = false;
                        for (int t = 0; 4 * t < int(tr.size()); ++t) {
                            const bool lv = tr[size_t(4 * t)] != 0;
                            acc = LiveRungAccum(acc, lv, t ? 1000.0 : 0.0, false);
                            if (oldRule && !lv) acc.onMs = 0.0;
                            latched = Rung2SwapLatch(latched, lv, acc.onMs, false, -1.0, false);
                            if (latched) return t;
                        }
                        return -1; };
                    const int aNew = swapAt(sNew, false), aOld = swapAt(sNew, true);
                    check(aNew >= 12 && aNew < 112 && (aOld < 0 || aNew <= aOld),
                          L"P613 T-A time to swap on the P508 12:100:20 replay (120 s): the summed live time swaps while the load runs, never later than the old rule",
                          std::format(L"swap at {} s (old reset-on-off rule: {}){}", aNew, aOld, aNew == aOld ? L"; same tick: this trace does not discriminate (T-B does)" : L""));
                    // T-B recurring: the real 12:3:20 trace (one short rung-2 visit) 3x back to back (60 s each; the gap > 30 s resets P508 anyway)
                    std::vector<int> rec3; for (int rep = 0; rep < 3; ++rep) rec3.insert(rec3.end(), i3.begin(), i3.end());
                    int v1end = 0; for (size_t i = 0; i < i3.size(); ++i) if (i3[i]) v1end = int(i / 4);
                    int dwell = 0; for (size_t i = 0; i < i3.size(); i += 4) dwell += i3[i] != 0;
                    const int bNew = swapAt(rec3, false), bOld = swapAt(rec3, true);
                    check(bNew > v1end && bNew < 180, L"P613 T-B a recurring real load (the 12:3:20 replay every 60 s): the summed live time swaps on a later visit",
                          std::format(L"live per visit {} s (1 s ticks), 1st visit ends {} s; swap at {} s (old rule {})", dwell, v1end, bNew, bOld));
                    check(!(bOld > v1end && bOld < 180), L"P613 T-B sensitivity: the old reset-on-off rule never swaps on the recurring load (row FAILS)",
                          std::format(L"old rule {}", bOld));
                }
                const int p1 = firstAt(fPer, 1), endPer = lastNonZero(fPer);
                bool perStays = p1 >= 0; for (int i = p1; perStays && i < 88; ++i) perStays &= fPer[size_t(i)] == 1;
                check(firstAt(fPer, 3) >= 48 && p1 > firstAt(fPer, 3) && p1 < 88 && perStays && firstAt(fPer, 2) < 0 && fPer.back() == 0,
                      L"late-load knob (P504/P508): persist: rung 2, then the FG step to 2X midpoints inside the window (pass rule 5), stays there to the window's end, back up after it",
                      std::format(L"rung 2 at {:.2f} s, level 1 at {:.2f} s, last non-normal window {:.2f} s", firstAt(fPer, 3) * 0.25, p1 * 0.25, endPer * 0.25));
                for (uint64_t g1 : { 6ull, 8ull }) {
                    const std::vector<int> pg = knobReplay(kp, true, kRung2DampFactor, 240, g1), ng = knobReplay(k, false, kRung2DampFactor, 240, g1);
                    check(firstAt(pg, 2) < 0 && firstAt(ng, 2) < 0 && firstAt(pg, 1) >= 0 && firstAt(ng, 1) >= 0 && pg.back() == 0 && ng.back() == 0,
                          L"late-load knob (P508): at 6 / 8 generated per window at 2X midpoints, persist and NOFAST never reach level 2", std::format(L"gen1 {}", g1));
                }
                {   // P511: the kit's 16:8:20 rows (60 s from the first frame); a row is too short if the final return > 39 s
                    const LateLoadCfg k16 = LateLoadFromEnv("16:8:20"), k16p = LateLoadFromEnv("16:8:20:persist");
                    const std::vector<int> a = knobReplay(k16, true), ap = knobReplay(k16p, true), an = knobReplay(k16, false), aOld = knobReplay(k16, true, 0);
                    const std::vector<int> ra = returns(a); const int lastA = lastNonZero(a), lastP = lastNonZero(ap), lastN = lastNonZero(an);
                    bool stepA = false; for (int v : a) stepA |= v == 1 || v == 2;
                    check(firstAt(a, 3) >= 64 && !stepA && a.back() == 0 && ap.back() == 0 && an.back() == 0 && firstAt(an, 2) < 0,
                          L"row length (P511): 16:8:20 replay, FAST / persist / NOFAST (report: final return vs the 39 s limit of a 45 s row)",
                          std::format(L"FAST: rung 2 at {:.2f} s, returns at {}flips 16-24 s {} (old rule {}), last rung-2 window {:.2f} s, final return {:.2f} s (old {:.2f} s) -> 45 s row {}; persist: rung 2 {:.2f} s, level 1 {:.2f} s, last non-normal {:.2f} s; NOFAST: level 1 {:.2f} s, last non-normal {:.2f} s",
                              firstAt(a, 3) * 0.25, retStr(ra), flips(a, 64, 96), flips(aOld, 64, 96), lastA * 0.25, (lastA + 1) * 0.25, (lastNonZero(aOld) + 1) * 0.25,
                              (lastA + 1) * 0.25 > 39.0 ? L"TOO SHORT (60 s)" : L"ok", firstAt(ap, 3) * 0.25, firstAt(ap, 1) * 0.25, lastP * 0.25, firstAt(an, 1) * 0.25, lastN * 0.25));
                }
                const int n1 = firstAt(nOn, 1);
                bool nStays = n1 >= 0; for (int i = n1; nStays && i < 88; ++i) nStays &= nOn[size_t(i)] == 1;
                check(n1 >= 48 && n1 < 88 && nStays && firstAt(nOn, 3) < 0 && firstAt(nOn, 2) < 0 && nOn.back() == 0,
                      L"late-load knob (P504/P508): without the fast model (NOFAST) the same knob takes the old FG step-down to level 1 (not 2), stays to the window's end, back after it",
                      std::format(L"level 1 at {:.2f} s, flips in the 10 s window {}, last non-normal window {:.2f} s", n1 * 0.25, flips(nOn, 48, 88), lastNonZero(nOn) * 0.25));
            }
            // P498 (d): every reader interleaving of the two stores (down: level then rung 2 off; up: rung 2 on then level)
            // gives a level-1 or level-3 group, never the normal model's full group (0); torn reads retry
            {
                struct St { bool r; int l; };
                const St down[3] = { { true, 0 }, { true, 1 }, { false, 1 } }, up[3] = { { false, 1 }, { true, 1 }, { true, 0 } };
                bool gap = false; int retries = 0;
                for (const St* seqSt : { down, up })
                    for (int i = 0; i < 3; ++i) for (int j = i; j < 3; ++j) for (int k = j; k < 3; ++k) {
                        if (seqSt[i].r != seqSt[k].r) { ++retries; continue; }
                        gap |= LadderLevelSent(LadderWanted(seqSt[j].l, seqSt[i].r), true) == 0;
                    }
                std::atomic<bool> r2{ true }, av{ true }; std::atomic<int> lv{ 0 };
                const int s3 = LadderSentConsistent(r2, lv, av);
                lv = 1; r2 = false;
                check(!gap && retries > 0 && s3 == 3 && LadderSentConsistent(r2, lv, av) == 1, L"ladder (P498 d): no full normal-model group between rung 2 and level 1 (either direction)",
                      std::format(L"{} torn interleavings retried", retries));
            }
            // P659 (review p653 finding 1): the ladder word {epoch, cap, level, half, rung 2}. The tick reads the word, the copier
            // brings a new graph in, then the tick stores its step. Each row has a sensitivity arm: the old separate compare-exchanges
            // (level / rung 2 atomics, P648) replayed on the same interleaving must land the step (or half of it), else the row proves nothing
            {
                // ABA: the copier writes exactly the values the tick read (level 0, rung 2 off); the step (level 0 -> 1) must be dropped
                std::atomic<uint64_t> w{ LadderPack({ 7, { 0, false, false }, 0 }) };
                uint64_t seen = w.load(); const uint64_t seenWas = seen;
                LadderWordNewGraph(w, 0);
                const bool newLanded = LadderWordStore(w, seen, { 1, false, false }, 0);
                const LadderWord after = LadderUnpack(w.load());
                std::atomic<int> oLv{ 0 }; std::atomic<bool> oR2{ false };   // the old scheme, same interleaving
                const int oSeenLv = oLv.load(); oR2.exchange(false); oLv = 0;
                int e = oSeenLv; const bool oldLanded = oLv.compare_exchange_strong(e, 1);
                check(!newLanded && seen == seenWas && after.epoch == 8 && after.pos.level == 0 && !after.pos.rung2On && after.cap == 0 && oldLanded,
                      L"ladder word (P659 ABA): a step judged on the old graph never lands on a new graph that has the same values (the old scheme lands it)",
                      std::format(L"new scheme landed {}, word after: epoch {} level {} rung 2 {}; old scheme landed {}", newLanded, after.epoch, after.pos.level, after.pos.rung2On, oldLanded));
            }
            {
                // partial publish: level 1 -> rung 2 (rung 2 on, level 0) while the copier resets to level 0: rung 2 must never be
                // left on alone; and rung 2 -> level 1 while the copier resets: the level must not land either
                std::atomic<uint64_t> w{ LadderPack({ 3, { 1, false, false }, 0 }) };
                uint64_t seen = w.load();
                LadderWordNewGraph(w, 0);
                const bool upLanded = LadderWordStore(w, seen, { 0, true, false }, 0);
                const LadderWord a1 = LadderUnpack(w.load());
                std::atomic<uint64_t> w2{ LadderPack({ 3, { 0, true, false }, 0 }) };
                uint64_t seen2 = w2.load();
                LadderWordNewGraph(w2, 0);
                const bool downLanded = LadderWordStore(w2, seen2, { 1, false, false }, 0);
                const LadderWord a2 = LadderUnpack(w2.load());
                // old scheme, up: rung 2 CAS false -> true wins (the copier wrote false), the level CAS 1 -> 0 loses (the copier wrote 0)
                std::atomic<int> oLv{ 1 }; std::atomic<bool> oR2{ false };
                oR2.exchange(false); oLv = 0;
                bool eb = false; const bool oR2Won = oR2.compare_exchange_strong(eb, true); int el = 1; const bool oLvWon = oLv.compare_exchange_strong(el, 0);
                const bool oldPartial = oR2Won && !oLvWon && oR2.load();
                // a success path chains: two stores in one tick from the same read, then the submit's one read
                std::atomic<uint64_t> w3{ LadderPack({ 0, { 1, false, false }, 0 }) };
                uint64_t s3 = w3.load();
                const bool c1 = LadderWordStore(w3, s3, { 0, true, false }, 0), c2 = LadderWordStore(w3, s3, { 0, false, false }, 0);
                const int sent = LadderSentWord(w3.load(), true);
                // handover without a change keeps the level (epoch + 1, rung 2 off)
                std::atomic<uint64_t> w4{ LadderPack({ 0, { 2, true, false }, 5 }) };
                LadderWordNewGraph(w4, -1);
                const LadderWord a4 = LadderUnpack(w4.load());
                check(!upLanded && !a1.pos.rung2On && a1.pos.level == 0 && !downLanded && a2.pos.level == 0 && !a2.pos.rung2On && oldPartial
                      && c1 && c2 && sent == 0 && a4.epoch == 1 && a4.pos.level == 2 && !a4.pos.rung2On && a4.cap == 0,
                      L"ladder word (P659 partial publish): rung 2 is never left on alone and no half of a step lands on a new graph (the old scheme leaves rung 2 on)",
                      std::format(L"up landed {} (rung 2 after {}), down landed {} (level after {}); old scheme partial {}; chain {} {} sent {}; keep-level {}",
                          upLanded, a1.pos.rung2On, downLanded, a2.pos.level, oldPartial, c1, c2, sent, a4.pos.level));
            }
            // P663: the half-step's inputs from their sources (LadderHalfFromSrc). Base = every input says yes at applied 8x -> half 4;
            // each row flips ONE input and keeps the base as its sensitivity arm (the base must give 4, else the row proves nothing)
            {
                const LadderHalfSrc base{ 8, true, 8, false, true, 8 };
                const int hBase = LadderHalfFromSrc(0, 0, base);
                {
                    // liveOk from the core field: live up to 7 (k 8 not live) -> none; up to 8 -> 4; an older core (structSize 768
                    // < 776) or a failed call reads 0 -> none
                    LadderHalfSrc a = base; a.liveMultMax = 7; LadderHalfSrc z = base; z.liveMultMax = 0;
                    const int older = LadderLiveMultMax(true, 768u, 776u, 8u), failed = LadderLiveMultMax(false, 776u, 776u, 8u), now = LadderLiveMultMax(true, 776u, 776u, 8u);
                    check(hBase == 4 && LadderHalfFromSrc(0, 0, a) == 0 && LadderHalfFromSrc(0, 0, z) == 0 && older == 0 && failed == 0 && now == 8,
                          L"ladder half (P663 liveOk): from the core's liveMultiplierMax: k above it, no live path, an older core or a failed call give no half (the field at k gives 4)",
                          std::format(L"base {}, live 7 -> {}, live 0 -> {}; reader older {} failed {} new {}", hBase, LadderHalfFromSrc(0, 0, a), LadderHalfFromSrc(0, 0, z), older, failed, now));
                }
                {
                    // the swap handover window: the new graph's stats say live up to 8 while the applied multiplier is still the old
                    // graph's; and a cache taken on another ladder epoch (statsOk false): both no half; the same inputs without -> 4
                    LadderHalfSrc ho = base; ho.handover = true; LadderHalfSrc ep = base; ep.statsOk = false;
                    LadderHalfSrc old6 = base; old6.appliedMult = 6; old6.evenFor = 6; old6.handover = true;   // old graph at 6x, new one live up to 8
                    LadderHalfSrc old6Arm = old6; old6Arm.handover = false;
                    check(LadderHalfFromSrc(0, 0, ho) == 0 && LadderHalfFromSrc(0, 0, ep) == 0 && LadderHalfFromSrc(0, 0, old6) == 0 && hBase == 4 && LadderHalfFromSrc(0, 0, old6Arm) == 3,
                          L"ladder half (P663 handover): no half while an old graph is attached (stats = new graph, m_mult = old) or from another epoch's stats (without: 4 / 3)",
                          std::format(L"handover {}, other epoch {}, old 6x in handover {} (arm {})", LadderHalfFromSrc(0, 0, ho), LadderHalfFromSrc(0, 0, ep), LadderHalfFromSrc(0, 0, old6), LadderHalfFromSrc(0, 0, old6Arm)));
                }
                {
                    // pinned values win: a pinned multiplier never half-steps; Auto owning it gives 4
                    LadderHalfSrc pin = base; pin.autoOwnsMult = false;
                    check(LadderHalfFromSrc(0, 0, pin) == 0 && hBase == 4, L"ladder half (P663 autoOwnsMult): a pinned multiplier never half-steps (Auto's own: 4)",
                          std::format(L"pinned {}, auto {}", LadderHalfFromSrc(0, 0, pin), hBase));
                }
                {
                    // evenCadence: Auto found the half uneven (0) or its value is for another multiplier (a stale tick: 4) -> none; and
                    // the Auto-side test itself: 8x of 23.976 at 120 Hz (half 4 = 95.9 fps) is uneven, at 96 Hz even, VRR always even
                    LadderHalfSrc un = base; un.evenFor = 0; LadderHalfSrc st = base; st.evenFor = 4;
                    const bool e120 = CadenceEven(120.0, 23.976 * 4), e96 = CadenceEven(95.904, 23.976 * 4);
                    check(LadderHalfFromSrc(0, 0, un) == 0 && LadderHalfFromSrc(0, 0, st) == 0 && hBase == 4 && !e120 && e96,
                          L"ladder half (P663 evenCadence): an uneven half or a stale Auto value blocks the half (even, for this multiplier: 4); Decide's test at k/2",
                          std::format(L"uneven {}, stale {}, even {}; 95.9 fps at 120 Hz even {}, at 95.904 Hz {}", LadderHalfFromSrc(0, 0, un), LadderHalfFromSrc(0, 0, st), hBase, e120, e96));
                }
                // the cap on keeps the frozen half whatever the inputs say now (P613), cap off follows them
                check(LadderHalfFromSrc(4, 4, LadderHalfSrc{ 4, true, 8, true, false, 0 }) == 4 && LadderHalfFromSrc(4, 0, LadderHalfSrc{ 4, true, 8, true, false, 0 }) == 0,
                      L"ladder half (P663): with the ladder cap on the published half stays frozen; with it off it follows the sources", L"");
            }
            // P667: the half ON, through the delivery tick's chain: sources -> LadderHalfFromSrc -> LadderAvailLive -> LadderCtlDown (a
            // pending half lands with LadderCtlTick at the applied multiplier = the cap). Base = every source says yes at applied 8x.
            {
                const LadderHalfSrc base{ 8, true, 8, false, true, 8 };
                auto down = [](LadderCtl c, const LadderHalfSrc& s, bool fast, int steps) {
                    int halfPub = 0, applied = s.appliedMult;
                    for (int i = 0; i < steps; ++i) {
                        LadderHalfSrc t = s; t.appliedMult = applied;
                        halfPub = LadderHalfFromSrc(halfPub, c.cap, t);
                        c = LadderCtlDown(c, LadderAvailLive(c, fast, halfPub, applied, applied), false);
                        if (c.pending) { applied = c.cap; c = LadderCtlTick(c, applied, 250.0); }
                    }
                    return c;
                };
                {
                    // order: with the fast model the first step is rung 2, the half only the second (rank 1 -> 2), 2X the third; with no fast
                    // model the half is the first rung; with no half the second step is 2X (arm)
                    const LadderCtl f1 = down({}, base, true, 1), f2 = down({}, base, true, 2), f3 = down({}, base, true, 3), n1 = down({}, base, false, 1);
                    LadderHalfSrc nh = base; nh.liveMultMax = 0; const LadderCtl a2 = down({}, nh, true, 2);
                    check(f1.pos.rung2On && !f1.pos.halfOn && f1.cap == 0 && f2.pos.halfOn && !f2.pos.rung2On && f2.cap == 4 && !f2.pending && f3.pos.level == 1 && f3.cap == 4
                          && n1.pos.halfOn && n1.cap == 4 && a2.pos.level == 1 && a2.cap == 0,
                          L"ladder half ON (P667 order): fast model first, the half second (landed at 4x), 2X third keeps the cap; no fast model -> the half first; no half -> 2X second",
                          std::format(L"fast: 1 rung2 {} half {} cap {}; 2 half {} cap {} pending {}; 3 level {} cap {}; no fast: half {} cap {}; no half: level {} cap {}",
                                      f1.pos.rung2On, f1.pos.halfOn, f1.cap, f2.pos.halfOn, f2.cap, f2.pending, f3.pos.level, f3.cap, n1.pos.halfOn, n1.cap, a2.pos.level, a2.cap));
                }
                {
                    // never: pinned multiplier, uneven half, handover window, older core (structSize 768 -> live max 0); each with its arm
                    // (the same source with that one input back to yes takes the half at the second step)
                    LadderHalfSrc pin = base; pin.autoOwnsMult = false;
                    LadderHalfSrc un = base; un.evenFor = 0;
                    LadderHalfSrc ho = base; ho.handover = true;
                    LadderHalfSrc old = base; old.liveMultMax = LadderLiveMultMax(true, 768u, 776u, 8u);
                    LadderHalfSrc nw = base; nw.liveMultMax = LadderLiveMultMax(true, 776u, 776u, 8u);
                    const LadderCtl cp = down({}, pin, true, 2), cu = down({}, un, true, 2), ch = down({}, ho, true, 2), co = down({}, old, true, 2), cn = down({}, nw, true, 2);
                    auto no = [](const LadderCtl& c) { return c.pos.level == 1 && !c.pos.halfOn && c.cap == 0; };
                    check(no(cp) && no(cu) && no(ch) && no(co) && cn.pos.halfOn && cn.cap == 4 && down({}, base, true, 2).pos.halfOn,
                          L"ladder half ON (P667 never): pinned multiplier, uneven half, swap handover window, older core -> 2X at the second step, no cap (arm: new core / all yes -> the half)",
                          std::format(L"pinned {}/{}, uneven {}/{}, handover {}/{}, older core {}/{}; new core half {} cap {}", cp.pos.level, cp.cap, cu.pos.level, cu.cap, ch.pos.level, ch.cap, co.pos.level, co.cap, cn.pos.halfOn, cn.cap));
                }
                {
                    // flush with a held cap (decision 2): half landed, backstop to 2X keeps the cap, flush lands on the half with the cap;
                    // arm: no cap -> full groups
                    const LadderCtl h = down({}, base, false, 1);
                    const LadderCtl b = LadderCtlBackstopTo(h, 1), fl = LadderCtlFlushUp(b);
                    LadderCtl bz = b; bz.cap = 0; const LadderCtl flz = LadderCtlFlushUp(bz);
                    check(b.pos.level == 1 && b.cap == 4 && fl.pos.halfOn && fl.cap == 4 && !flz.pos.halfOn && flz.pos.level == 0 && flz.cap == 0,
                          L"ladder half ON (P667 flush): a held cap survives the backstop and the flush lands on the half with it (no cap: full groups)",
                          std::format(L"backstop level {} cap {}; flush half {} cap {}; no-cap flush half {} level {}", b.pos.level, b.cap, fl.pos.halfOn, fl.cap, flz.pos.halfOn, flz.pos.level));
                }
                {
                    // half unavailable (published 0, or a dead half) = the old ladder exactly: every valid state against LadderDown /
                    // LadderUp / LadderDownBackstop / the flush to full; arm: the half available makes the (0, rung 2) down differ
                    int diffs = 0, cases = 0, armDiff = 0;
                    for (int lvl = 0; lvl <= 2; ++lvl) for (int r2 = 0; r2 <= (lvl == 0 ? 1 : 0); ++r2) for (int fast = 0; fast <= 1; ++fast) for (int dead = 0; dead <= 1; ++dead) {
                        LadderCtl c; c.pos = { lvl, r2 != 0, false }; c.halfDead = dead != 0;
                        const RungAvail a = LadderAvailLive(c, fast != 0, dead ? 4 : 0, 8, 8);
                        const LadderState od = LadderDown(lvl, r2 != 0, fast != 0); const LadderCtl nd = LadderCtlDown(c, a, false);
                        diffs += !(nd.pos.level == od.level && nd.pos.rung2On == od.rung2On && !nd.pos.halfOn && nd.cap == 0); ++cases;
                        const LadderState ob = LadderDownBackstop(lvl); const LadderCtl nb = LadderCtlDown(c, a, true);
                        diffs += !(nb.pos.level == ob.level && nb.pos.rung2On == ob.rung2On && nb.cap == 0); ++cases;
                        if (lvl > 0) {
                            const LadderState ou = LadderUp(lvl, fast != 0); const LadderCtl nu = LadderCtlUp(c, a);
                            diffs += !(nu.pos.level == ou.level && nu.pos.rung2On == ou.rung2On && !nu.pos.halfOn && nu.cap == 0); ++cases;
                            const LadderCtl nf = LadderCtlFlushUp(c);
                            diffs += !(nf.pos.level == 0 && !nf.pos.rung2On && !nf.pos.halfOn && nf.cap == 0); ++cases;
                        }
                        if (lvl == 0 && r2 && !dead) { const LadderCtl h = LadderCtlDown(c, LadderAvailLive(c, fast != 0, 4, 8, 8), false); armDiff += h.pos.halfOn; }
                    }
                    check(diffs == 0 && cases == 48 && armDiff == 2, L"ladder half ON (P667 half-off regression): with the half unavailable every down / backstop / up / flush equals the old ladder (arm: half available differs)",
                          std::format(L"diffs {} of {} cases, arm differs {} of 2", diffs, cases, armDiff));
                }
                {
                    // the lift window: half -> up lifts cap 4 while 4x still runs: the sources now give half 2 (of 4) but no half is offered until
                    // the applied multiplier left 4 (else 8 -> 4 -> 2); the lift landing at 8 clears it; a half computed for another multiplier is 0
                    LadderCtl h = down({}, base, false, 1); h.pos = { 0, false, true };
                    const LadderCtl u = LadderCtlUp(h, { false, 4 });
                    LadderHalfSrc at4 = base; at4.appliedMult = 4; at4.evenFor = 4; const int pub4 = LadderHalfFromSrc(0, u.cap, at4);
                    LadderCtl noGuard = u; noGuard.liftedCap = 0;
                    const LadderCtl landed = LadderCtlTick(u, 8, 250.0);
                    check(u.cap == 0 && u.liftedCap == 4 && pub4 == 2 && LadderAvailLive(u, false, pub4, 4, 4).half == 0 && LadderAvailLive(noGuard, false, pub4, 4, 4).half == 2
                          && landed.liftedCap == 0 && LadderAvailLive(landed, false, 4, 8, 8).half == 4 && LadderAvailLive(landed, false, 4, 8, 4).half == 0 && LadderAvailLive(landed, false, 2, 4, 8).half == 0,
                          L"ladder half ON (P667 lift window): no k/4 half while the lifted cap still runs (arm without the guard: 2); after the lift lands 4 again; a half for another multiplier: 0",
                          std::format(L"lift cap {} lifted {}; pub at 4x {}; offered {} (no guard {}); landed lifted {} offered {}", u.cap, u.liftedCap, pub4, LadderAvailLive(u, false, pub4, 4, 4).half,
                                      LadderAvailLive(noGuard, false, pub4, 4, 4).half, landed.liftedCap, LadderAvailLive(landed, false, 4, 8, 8).half));
                }
                {
                    // the carried cap (Auto -> TryApplyLive): the ladder cap is carried only when it is the cap Decide got; 8 -> 4 with it carried
                    // and 4 -> 8 at its lift are ladder steps (no new graph); arm: nothing carried -> a new graph (the ladder resets)
                    const bool c4 = LadderCapCarried(4, 4) == 4 && LadderCapCarried(4, 3) == 0 && LadderCapCarried(4, 0) == 0 && LadderCapCarried(0, 3) == 0;
                    const LiveApplyReset dn = LadderLiveApplyReset(true, LadderMultStep(8, 4, 0, 4)), upl = LadderLiveApplyReset(true, LadderMultStep(4, 8, 4, 0)),
                                         arm = LadderLiveApplyReset(true, LadderMultStep(8, 4, 0, 0));
                    check(c4 && !dn.newGraph && dn.clearHist && !upl.newGraph && upl.clearHist && arm.newGraph,
                          L"ladder half ON (P667 carried cap): the k/2 apply and its lift keep the ladder (history cleared); an uncarried change is a new graph",
                          std::format(L"carried ok {}; down new graph {}, lift new graph {}, uncarried new graph {}", c4, dn.newGraph, upl.newGraph, arm.newGraph));
                }
            }
            // P673 (round A, wiring off): the per-frame-cost rung as a gate in front of the frame-rate steps. Avail: fast / half 4 / cost 3
            {
                const RungAvail all{ true, 4, 3 }, noFast{ false, 4, 3 }, pinned{ true, 4, 0 };
                const LadderCostSig none{}, land{ false, false, true }, same{ false, true, false }, opened{ true, false, false };
                {
                    // no fast model: the first action is the cost ask (pos unchanged, no cap), not the half; arm: cost 0 -> the half
                    const LadderCtl c = LadderCtlDown({}, noFast, false), arm = LadderCtlDown({}, { false, 4, 0 }, false);
                    check(c.costPending && c.costAsk == 3 && c.pos == LadderPos{} && c.cap == 0 && !c.pending && arm.pos.halfOn && arm.cap == 4,
                          L"ladder cost rung (P673 no fast): the first step asks the cheaper per-frame graph, not the half (arm: cost 0 -> the half)",
                          std::format(L"pending {} ask {} rank {} cap {}; arm half {} cap {}", c.costPending, c.costAsk, LadderRank(c.pos), c.cap, arm.pos.halfOn, arm.cap));
                }
                {
                    // fast present: fast, then the cost ask, landed (taken), then the half with cost still published; arm: taken cleared -> re-asks
                    const LadderCtl f1 = LadderCtlDown({}, all, false), f2 = LadderCtlDown(f1, all, false), l = LadderCtlTick(f2, 8, 250.0, land);
                    const LadderCtl f3 = LadderCtlDown(l, all, false);
                    LadderCtl armIn = l; armIn.costTaken = false; const LadderCtl arm = LadderCtlDown(armIn, all, false);
                    check(f1.pos.rung2On && !f1.costPending && f2.costPending && f2.pos.rung2On && !f2.pos.halfOn && !l.costPending && l.costTaken && l.pos == f2.pos
                          && f3.pos.halfOn && f3.cap == 4 && f3.pending && !f3.costPending && arm.costPending && !arm.pos.halfOn,
                          L"ladder cost rung (P673 fast): fast, then the cost rung, landed, then the half (arm: not taken -> asks again, no half)",
                          std::format(L"1 rung2 {}; 2 cost {} rung2 {}; landed taken {}; 3 half {} cap {}; arm cost {} half {}", f1.pos.rung2On, f2.costPending, f2.pos.rung2On, l.costTaken, f3.pos.halfOn, f3.cap, arm.costPending, arm.pos.halfOn));
                }
                {
                    // pinned upscaler (cost 0): fast then the half; arm = cost published -> the cost rung at step 2
                    const LadderCtl p1 = LadderCtlDown({}, pinned, false), p2 = LadderCtlDown(p1, pinned, false), a2 = LadderCtlDown(p1, all, false);
                    check(p1.pos.rung2On && p2.pos.halfOn && p2.cap == 4 && !p2.costPending && a2.costPending && !a2.pos.halfOn,
                          L"ladder cost rung (P673 pinned): cost 0 -> fast then the half (arm: cost published -> the cost rung at step 2)",
                          std::format(L"1 rung2 {}; 2 half {} cap {} cost {}; arm cost {}", p1.pos.rung2On, p2.pos.halfOn, p2.cap, p2.costPending, a2.costPending));
                }
                {
                    // cost pending: the normal down holds at rank 0, rank 1 and 2X; the backstop and the rate-change cost step (BackstopTo 1 / 2,
                    // orchestrator decision 12-06) step with the cost pending kept and its timer counting; arm: not pending -> the half
                    const LadderCtl p0 = LadderCtlDown({}, noFast, false), p1 = LadderCtlDown(LadderCtlDown({}, all, false), all, false);
                    LadderCtl p2 = p0; p2.pos = { 1, false, false };
                    const LadderCtl h0 = LadderCtlDown(p0, noFast, false), h1 = LadderCtlDown(p1, all, false), h2 = LadderCtlDown(p2, noFast, false);
                    const bool hold = h0.pos == p0.pos && h0.costPending && h1.pos == p1.pos && !h1.pos.halfOn && h2.pos == p2.pos && h0.cap == 0 && h1.cap == 0;
                    const LadderCtl b = LadderCtlTick(LadderCtlDown(p1, all, true), 8, 250.0), r1 = LadderCtlTick(LadderCtlBackstopTo(p1, 1), 8, 250.0),
                                    r2 = LadderCtlTick(LadderCtlBackstopTo(p0, 2), 8, 250.0);
                    auto ex = [](const LadderCtl& c, int lvl) { return c.pos.level == lvl && !c.pos.rung2On && c.costPending && c.costPendingMs == 250.0; };
                    LadderCtl np = p1; np.costPending = false; np.costTaken = 3; const LadderCtl arm = LadderCtlDown(np, all, false);
                    check(hold && ex(b, 1) && ex(r1, 1) && ex(r2, 2) && arm.pos.halfOn,
                          L"ladder cost rung (P673 pending): no half / 2X / none step while the swap is pending; the backstop and the rate-change cost step still step (arm: not pending -> the half)",
                          std::format(L"hold {}; backstop level {} pending {} ms {}; rate 1 level {} pending {}; rate 2 level {} pending {}; arm half {}",
                                      hold, b.pos.level, b.costPending, b.costPendingMs, r1.pos.level, r1.costPending, r2.pos.level, r2.costPending, arm.pos.halfOn));
                }
                {
                    // give-up: 10 s with no swap opened -> dead -> the next down is the half; 9.75 s still pending; an opened swap waits past 10 s
                    // (gives up at 30 s); Decide's same graph at once; give-up and landed never move pos or cap (after a backstop: 2X kept, cap kept)
                    LadderCtl g = LadderCtlDown({}, noFast, false);
                    for (int i = 0; i < 39; ++i) g = LadderCtlTick(g, 8, 250.0, none);
                    const bool at975 = g.costPending && !g.costDead && LadderCtlDown(g, noFast, false).pos == LadderPos{};
                    const LadderCtl g40 = LadderCtlTick(g, 8, 250.0, none), gh = LadderCtlDown(g40, noFast, false);
                    const LadderCtl o40 = LadderCtlTick(g, 8, 250.0, opened);
                    LadderCtl o = o40; for (int i = 0; i < 80; ++i) o = LadderCtlTick(o, 8, 250.0, opened);
                    const LadderCtl s1 = LadderCtlTick(LadderCtlDown({}, noFast, false), 8, 250.0, same);
                    LadderCtl bs = LadderCtlDown(LadderCtlDown({}, noFast, false), noFast, true); bs.cap = 4; bs.pending = false;
                    const LadderCtl bsg = LadderCtlTick(bs, 8, 250.0, same), bsl = LadderCtlTick(bs, 8, 250.0, land);
                    // both timers independent: a half pending (cap 4, 1 s in) with the cost pending: the cost gives up, the half keeps waiting
                    LadderCtl both = bs; both.pos = { 0, false, true }; both.pending = true; both.pendingMs = 1000.0;
                    const LadderCtl bg = LadderCtlTick(both, 8, 250.0, same);
                    check(at975 && g40.costDead && !g40.costPending && gh.pos.halfOn && gh.cap == 4 && o40.costPending && !o.costPending && o.costDead
                          && s1.costDead && bsg.costDead && bsg.pos.level == 1 && bsg.cap == 4 && bsl.costTaken && bsl.pos.level == 1 && bsl.cap == 4
                          && bg.costDead && bg.pending && bg.pendingMs == 1250.0 && bg.cap == 4 && !bg.halfDead,
                          L"ladder cost rung (P673 give-up): 10 s with no swap -> dead -> the half next (arm: 9.75 s holds); an opened swap waits to 30 s; same graph at once; pos / cap never moved",
                          std::format(L"9.75 s pending {}; 10 s dead {} next half {} cap {}; opened at 10 s pending {}, at 30 s dead {}; same graph dead {}; after backstop level {} cap {} (landed level {}); both: half pending {} ms {}",
                                      g.costPending, g40.costDead, gh.pos.halfOn, gh.cap, o40.costPending, o.costDead, s1.costDead, bsg.pos.level, bsg.cap, bsl.pos.level, bg.pending, bg.pendingMs));
                }
                {
                    // regression: cost 0 = cost published but dead (or taken) over the 48 cases (down / backstop / up / flush); arm: a live cost differs
                    // in the downs at (0, no rung 2, no fast) and (0, rung 2), half dead or not = 6 states
                    auto same2 = [](const LadderCtl& x, const LadderCtl& y) { return x.pos == y.pos && x.cap == y.cap && x.pending == y.pending && x.costPending == y.costPending; };
                    int diffs = 0, cases = 0, armDiff = 0;
                    for (int lvl = 0; lvl <= 2; ++lvl) for (int r2 = 0; r2 <= (lvl == 0 ? 1 : 0); ++r2) for (int fast = 0; fast <= 1; ++fast) for (int dead = 0; dead <= 1; ++dead) {
                        LadderCtl c; c.pos = { lvl, r2 != 0, false }; c.halfDead = dead != 0;
                        LadderCtl cd = c; cd.costDead = true; LadderCtl ct = c; ct.costTaken = 3;   // P676: taken = the landed code
                        const RungAvail a0{ fast != 0, 4, 0 }, a3{ fast != 0, 4, 3 };
                        diffs += !same2(LadderCtlDown(c, a0, false), LadderCtlDown(cd, a3, false)) + !same2(LadderCtlDown(c, a0, false), LadderCtlDown(ct, a3, false)); ++cases;
                        diffs += !same2(LadderCtlDown(c, a0, true), LadderCtlDown(cd, a3, true)); ++cases;
                        if (lvl > 0) { diffs += !same2(LadderCtlUp(c, a0), LadderCtlUp(cd, a3)); ++cases; diffs += !same2(LadderCtlFlushUp(c), LadderCtlFlushUp(cd)); ++cases; }
                        armDiff += !same2(LadderCtlDown(c, a0, false), LadderCtlDown(c, a3, false));
                    }
                    check(diffs == 0 && cases == 48 && armDiff == 6, L"ladder cost rung (P673 regression): cost 0 = a dead / taken cost rung in every down / backstop / up / flush (arm: a live cost differs in 6 states)",
                          std::format(L"diffs {} of {} cases, arm differs {} of 6", diffs, cases, armDiff));
                }
            }
            {   // P676 (B1): taken is keyed to the code: a tighter code re-arms the rung; landed keeps the cap (costAsk), a give-up withdraws it
                const LadderCostSig land{ false, false, true }, same{ false, true, false };
                LadderCtl t; t.costTaken = 2;
                const LadderCtl re = LadderCtlDown(t, { false, 4, 3 }, false), st = LadderCtlDown(t, { false, 4, 2 }, false);
                const bool avail = LadderAvailNow(t, { false, 4, 2 }).cost == 0 && LadderAvailNow(t, { false, 4, 3 }).cost == 3;
                check(avail && re.costPending && re.costAsk == 3 && !re.pos.halfOn && !st.costPending && st.pos.halfOn,
                      L"ladder cost rung (P676 several steps): taken code 2, Auto publishes 3 -> asks again (arm: 2 again -> the half)",
                      std::format(L"avail {}; code 3 ask {} {}; code 2 ask {} half {}", avail, re.costPending, re.costAsk, st.costPending, st.pos.halfOn));
                const LadderCtl ask = LadderCtlDown({}, { false, 4, 3 }, false), l = LadderCtlTick(ask, 8, 250.0, land), g = LadderCtlTick(ask, 8, 250.0, same);
                // a later step that gives up keeps the earlier landed cap: taken 2 (ask 2), re-ask 3, same graph -> ask back to 2
                LadderCtl t2; t2.costTaken = 2; t2.costAsk = 2;
                const LadderCtl g2 = LadderCtlTick(LadderCtlDown(t2, { false, 4, 3 }, false), 8, 250.0, same);
                check(l.costTaken == 3 && l.costAsk == 3 && !l.costPending && g.costDead && g.costAsk == 0 && ask.costAsk == 3 && g2.costDead && g2.costAsk == 2 && g2.costTaken == 2,
                      L"ladder cost rung (P676 ask after the pending): landed keeps the cap in force (ask 3, taken 3); a give-up withdraws it, back to the last landed code (arm: landed -> kept)",
                      std::format(L"landed ask {} taken {}; give-up ask {} dead {}; later give-up ask {} taken {}", l.costAsk, l.costTaken, g.costAsk, g.costDead, g2.costAsk, g2.costTaken));
            }
            {   // P681 (B2a): the ladder word carries the cost ask; a word with no cost packs to the old value; a new graph clears the ask
                const LadderWord base{ 9, { 1, true, true }, 4 };
                const uint64_t oldVal = (uint64_t(9) << 32) | (uint64_t(4) << 16) | (uint64_t(1) << 8) | 2u | 1u;
                LadderWord wc = base; wc.costAsk = 5; wc.costPending = true;
                const LadderWord u = LadderUnpack(LadderPack(wc)), u7 = LadderUnpack(LadderPack({ 9, { 1, true, true }, 4, 7, false }));
                std::atomic<uint64_t> w{ LadderPack(base) }; uint64_t seen = w.load();
                const bool st = LadderWordStore(w, seen, { 0, true, false }, 0, 3, true);
                const LadderWord ws = LadderUnpack(w.load());
                std::atomic<uint64_t> wk{ w.load() };
                LadderWordNewGraph(w, -1); const LadderWord wn = LadderUnpack(w.load());
                LadderWordNewGraph(wk, -1, true); const LadderWord wkn = LadderUnpack(wk.load());   // P721: keepCost (no source change pending)
                check(LadderPack(base) == oldVal && LadderPack(wc) != oldVal && u.costAsk == 5 && u.costPending && u.epoch == 9 && u.cap == 4 && u.pos == base.pos
                      && u7.costAsk == 7 && !u7.costPending && st && ws.costAsk == 3 && ws.costPending && wn.costAsk == 0 && !wn.costPending && wn.epoch == 10
                      && wkn.costAsk == 3 && wkn.costPending && wkn.epoch == 10 && wkn.cap == 0 && !wkn.pos.rung2On && !wkn.pos.halfOn,
                      L"ladder word (P681/P721): cost ask + pending round-trip, other fields intact; no cost = the old value (arm: cost bits set differ); a new graph with a source change pending clears the ask, otherwise keeps it (rung 2 / half / cap cleared)",
                      std::format(L"old {} cost {}; ask {} pending {}; ask 7 {}; stored {} ask {} {}; new graph ask {} {} epoch {}; kept ask {} {} epoch {} cap {}", LadderPack(base) == oldVal, LadderPack(wc) != oldVal,
                                  u.costAsk, u.costPending, u7.costAsk, st, ws.costAsk, ws.costPending, wn.costAsk, wn.costPending, wn.epoch, wkn.costAsk, wkn.costPending, wkn.epoch, wkn.cap));
            }
            {   // P721 (B2b-2b part 1b) T1: no cost code while ANY swap is open; arm: the P681 rule (latch && (asked || open)) lets an open swap without the latch through
                int bad = 0, armDiff = 0;
                for (int l = 0; l <= 1; ++l) for (int a = 0; a <= 1; ++a) for (int s = 0; s <= 1; ++s) {
                    const bool b = LadderCostCodeBlocked(l != 0, a != 0, s != 0);
                    bad += b != (s != 0 || (l != 0 && a != 0));
                    armDiff += b != (l != 0 && (a != 0 || s != 0));
                }
                const bool openNoLatch = LadderCostCodeBlocked(false, false, true), idle = LadderCostCodeBlocked(false, false, false);
                check(bad == 0 && openNoLatch && !idle && armDiff == 2, L"ladder (P721): no cost code while any swap is open (latch or not); the latch's asked rebuild blocks too; arm: the P681 rule differs in 2 of 8",
                      std::format(L"bad {} open/no latch {} idle {} arm diffs {}", bad, openNoLatch, idle, armDiff));
            }
            {   // P721 T2: no up-step while the cost step is pending; arm: the same ctl with nothing pending steps up
                LadderCtl c; c.pos = { 1, false, false }; c.costPending = true; c.costAsk = 4;
                LadderCtl cf = c; cf.costPending = false;
                const RungAvail av{ true, 4, 0 };
                const LadderCtl u = LadderCtlUp(c, av), uf = LadderCtlUp(cf, av);
                check(!LadderUpOk(c) && u.pos == c.pos && u.cap == c.cap && !u.pending && LadderUpOk(cf) && !(uf.pos == cf.pos),
                      L"ladder (P721): no up-step while the per-frame-cost step is pending (LadderUpOk, every up caller); arm: nothing pending -> the up moves",
                      std::format(L"ok {} pos {} {} | arm ok {} level {} rung2 {} half {}", LadderUpOk(c), u.pos.level, u.pos.rung2On, LadderUpOk(cf), uf.pos.level, uf.pos.rung2On, uf.pos.halfOn));
            }
            {   // P721 T3: the landing swap keeps the cap: the tick top as one pure step (reset, clear, re-seed, signal, tick)
                LadderWord w0; w0.epoch = 20; w0.costAsk = 4; w0.costPending = true;
                LadderCostMem m; m.ask = 4; m.pending = true; m.pendingMs = 500.0; m.askEpoch = 20;
                LadderCtl ctl = LadderCtlReseed({}, m);
                std::atomic<uint64_t> wk{ LadderPack(w0) }, wc{ LadderPack(w0) };
                const uint64_t seen = wk.load();
                LadderWordNewGraph(wk, 0, true); LadderWordNewGraph(wc, 0, false);
                const uint64_t nk = wk.load(), nc0 = wc.load();
                // before Auto answers on the new epoch (seen 0): keep -> nothing to republish (the word already carries the ask); arm: cleared word -> republish (the gap)
                const LadderTickTopOut a = LadderTickTop(ctl, m, true, seen, nk, 0, false, {}, false, 2, 250.0);
                const LadderTickTopOut g = LadderTickTop(ctl, m, true, seen, nc0, 0, false, {}, false, 2, 250.0);
                // Auto answered on the new epoch (code 4, same): Landed, the cap (ask 4) kept, taken 4
                const LadderTickTopOut l = LadderTickTop(ctl, m, true, seen, nk, 0, false, { 21, 4, true, false }, false, 2, 250.0);
                // arm: a source change clears it (ask 0; the kept word is republished to 0)
                const LadderTickTopOut sc = LadderTickTop(ctl, m, true, seen, nk, 0, true, { 21, 4, true, false }, false, 2, 250.0);
                check(LadderUnpack(nk).costAsk == 4 && LadderUnpack(nk).costPending && a.reset && a.was.costAsk == 4 && a.nc.costPending && !a.publish
                      && g.reset && LadderUnpack(nc0).costAsk == 0 && g.publish
                      && l.reset && !l.nc.costPending && !l.nc.costDead && l.nc.costAsk == 4 && l.nc.costTaken == 4 && l.publish
                      && sc.reset && sc.was.costAsk == 0 && sc.nc.costAsk == 0 && !sc.nc.costPending && sc.mem.ask == 0 && sc.publish,
                      L"ladder (P721): the landing swap keeps the cap: the new graph carries ask 4, the tick top re-seeds it with nothing to republish; Auto's answer on the new epoch lands it (ask 4 kept, taken 4); arms: a cleared word needs a republish (the gap); a source change clears it",
                      std::format(L"kept {} {} | pre: reset {} ask {} pending {} publish {} | gap: word ask {} publish {} | landed: pending {} dead {} ask {} taken {} | src: ask {} mem {} publish {}",
                                  LadderUnpack(nk).costAsk, LadderUnpack(nk).costPending, a.reset, a.was.costAsk, a.nc.costPending, a.publish, LadderUnpack(nc0).costAsk, g.publish,
                                  l.nc.costPending, l.nc.costDead, l.nc.costAsk, l.nc.costTaken, sc.was.costAsk, sc.mem.ask, sc.publish));
            }
            {   // P681 (B2a): the delivery tick passes the published code; dead / taken zero it; the hold and the rebuild rule
                LadderCtl c, dead, taken; dead.costDead = true; taken.costTaken = 3;
                const RungAvail a = LadderAvailLive(c, false, 0, 8, 8, 3), a0 = LadderAvailLive(c, false, 0, 8, 8);
                const bool pass = a.cost == 3 && a0.cost == 0 && LadderAvailLive(dead, false, 0, 8, 8, 3).cost == 0 && LadderAvailLive(taken, false, 0, 8, 8, 3).cost == 0
                                  && LadderAvailLive(taken, false, 0, 8, 8, 4).cost == 4;
                const LadderCtl asked = LadderCtlDown(c, a, false), plain = LadderCtlDown(c, a0, false);
                check(pass && asked.costPending && asked.costAsk == 3 && asked.pos == LadderPos{} && !plain.costPending,
                      L"ladder cost rung (P681 delivery): the published code reaches the gate (full, no fast -> ask 3); dead / taken 3 -> 0, code 4 re-arms (arm: cost 0 -> no ask)",
                      std::format(L"cost {} (none {}); dead {} taken {} / 4: {}; asked {} {}; arm {}", a.cost, a0.cost, LadderAvailLive(dead, false, 0, 8, 8, 3).cost,
                                  LadderAvailLive(taken, false, 0, 8, 8, 3).cost, LadderAvailLive(taken, false, 0, 8, 8, 4).cost, asked.costPending, asked.costAsk, plain.costPending));
                LadderCtl half; half.pending = true;
                check(LadderStepHeld(asked, false) && !LadderStepHeld(asked, true) && LadderStepHeld(half, false) && !LadderStepHeld(c, false),
                      L"ladder (P681 stepDown hold): no ordinary step while the cost rung (or the half) is pending; the backstop steps (arm: nothing pending -> steps)",
                      std::format(L"cost {} backstop {} half {} none {}", LadderStepHeld(asked, false), LadderStepHeld(asked, true), LadderStepHeld(half, false), LadderStepHeld(c, false)));
                // rebuild rule: the latch yields to a pending cost rung unless its own rebuild is in flight
                const bool yield = !LadderSwapLatchCostFirst(true, true, false), keep = LadderSwapLatchCostFirst(true, true, true),
                           sets = LadderSwapLatchCostFirst(true, false, false), off = !LadderSwapLatchCostFirst(false, false, true);
                check(yield && keep && sets && off,
                      L"ladder (P681 rebuild rule): cost pending + no latch rebuild -> the latch waits (arms: rebuild in flight -> kept; no cost pending -> sets)",
                      std::format(L"yield {} keep {} sets {} off {}", yield, keep, sets, off));
                // P757: a cost ask between the Auto tick's word read and its apply makes the plan stale (the tick ends, the next one yields
                // the latch); a cost ask leaves epoch and cap as they were (LadderWordStore), so the ask case differs in ask + pending only
                {
                    const bool askNew = LadderPlanStale(7, 0, 0, false, 7, 0, 3, true), landed = LadderPlanStale(7, 0, 3, true, 7, 0, 3, false),
                               quiet = !LadderPlanStale(7, 4, 3, true, 7, 4, 3, true), epoch = LadderPlanStale(7, 0, 0, false, 8, 0, 0, false);
                    check(askNew && landed && quiet && epoch,
                          L"ladder (P757): an ask / landing since the tick's word read -> plan stale (no apply this tick); unchanged word -> not stale; epoch moved -> stale (P667 kept)",
                          std::format(L"ask {} landed {} quiet {} epoch {}", askNew, landed, quiet, epoch));
                }
                // P765: the swap-start re-check as a sequence (the real helpers): a plan made at ask 0; the delivery side asks code 3 (pending)
                // between Auto's re-read and the copier's pickup -> dropped at the swap start; the next tick takes the ask as an input
                // (LadderAskInput, acted = the old tick's ask) and its plan under 3 swaps once. Flipping arm: the ask does not move -> the
                // swap starts at once as before
                {
                    struct Run { int swaps = 0, swapAsk = -1, drops = 0; };
                    const auto run = [](bool askMoves) {
                        Run r; int acted = 0, planAsk = 0; bool planPend = false;   // tick T: word read at ask 0, nothing pending; plan made
                        const int askN = askMoves ? 3 : 0; const bool pendN = askMoves;   // the word at the copier's pickup
                        for (int tick = 0; tick < 3 && r.swaps == 0; ++tick) {
                            if (tick > 0) {   // Auto's next tick: one word read; replans only on an input (the moved pending ask)
                                if (!LadderAskInput(askN, acted, pendN)) break;
                                acted = askN; planAsk = askN; planPend = pendN;
                            }
                            if (LadderSwapStartDrop(true, planAsk, planPend, askN, pendN)) ++r.drops;
                            else { ++r.swaps; r.swapAsk = planAsk; }
                        }
                        return r;
                    };
                    const Run moved = run(true), still = run(false);
                    // model arm (labelled a model, not the filter): no swap-start check -> the stale plan swaps, then the ask's input swaps again
                    const int modelNoDrop = 1 + (LadderAskInput(3, 0, true) ? 1 : 0);
                    const bool raised = LadderSwapStartDrop(true, 3, true, 4, true), noSwap = !LadderSwapStartDrop(false, 0, false, 3, true);
                    check(moved.drops == 1 && moved.swaps == 1 && moved.swapAsk == 3 && still.drops == 0 && still.swaps == 1 && still.swapAsk == 0
                              && modelNoDrop == 2 && raised && noSwap,
                          L"ladder (P765): ask moved between the plan and the swap start -> no swap, the next tick swaps once under the ask (arm: ask unchanged -> swaps as before; model without the check: 2 swaps); a raised pending ask drops too; no swap -> no drop",
                          std::format(L"moved drops {} swaps {} under {}; still drops {} swaps {} under {}; model {}; raised {} noSwap {}",
                                      moved.drops, moved.swaps, moved.swapAsk, still.drops, still.swaps, still.swapAsk, modelNoDrop, raised, noSwap));
                }
                static_assert(kLadderCostLive, "P733: the cost rung's delivery switch is ON");
                check(kLadderCostLive && LadderCostDeliverCode(kLadderCostLive, 3, false) == 3 && LadderCostDeliverCode(false, 3, false) == 0,
                      L"ladder (P733): the cost rung's delivery switch is ON (Auto plans under the ask, the memory survives the new graph, the five switch rows pass); arm: switch off -> code 0",
                      std::format(L"live {} code {} off {}", kLadderCostLive, LadderCostDeliverCode(kLadderCostLive, 3, false), LadderCostDeliverCode(false, 3, false)));
                // P745 (retire lag): a ladder new graph / epoch-only landing wakes Auto's tick (republishes the zeroed cost code at once)
                const bool wLad = AutoTickWakes(5, 5, 7, 8), wRate = AutoTickWakes(5, 6, 7, 7), wNone = AutoTickWakes(5, 5, 7, 7);
                check(wLad && wRate && !wNone,
                      L"ladder (P745): a landing (ladder serial moved) wakes Auto's tick like a rate change; arm: nothing moved -> no early tick",
                      std::format(L"ladder {} rate {} none {}", wLad, wRate, wNone));
                // P749 (hold until republished): no rung after a landing until Auto published for it or 1 s passed; the backstop steps
                const bool hHeld = LadderPostLandHeld(false, 8, 7, 200.0), hNeg = LadderPostLandHeld(false, 8, 7, -5.0), hPub = LadderPostLandHeld(false, 8, 8, 200.0),
                           hOld = LadderPostLandHeld(false, 8, 7, kPostLandHoldMs), hBack = LadderPostLandHeld(true, 8, 7, 200.0);
                check(hHeld && hNeg && !hPub && !hOld && !hBack,
                      L"ladder (P749): after a landing no rung until Auto republished the cost code (or 1 s); arms: republished / 1 s / backstop -> not held",
                      std::format(L"held {} neg {} republished {} 1s {} backstop {}", hHeld, hNeg, hPub, hOld, hBack));
                // P756 (C1, recovery order): the upscaler ask comes down one code at a time, only at full with nothing pending
                {
                    LadderCtl full; full.costAsk = 3; full.costTaken = 3;
                    LadderCtl half = full; half.pos.halfOn = true; half.cap = 4;
                    LadderCtl lv1 = full; lv1.pos.level = 1; LadderCtl r2 = full; r2.pos.rung2On = true; LadderCtl pend = full; pend.pending = true;
                    LadderCtl cp = full; cp.costPending = true; LadderCtl dead = full; dead.costDead = true; LadderCtl none;
                    const LadderCtl armL = LadderCostLower(full), halfL = LadderCostLower(half);
                    const bool blocked = !LadderCostLowerOk(half) && !LadderCostLowerOk(lv1) && !LadderCostLowerOk(r2) && !LadderCostLowerOk(pend)
                                         && !LadderCostLowerOk(cp) && !LadderCostLowerOk(dead) && !LadderCostLowerOk(none);
                    check(blocked && !halfL.costPending && halfL.costAsk == 3 && halfL.costTaken == 3 && LadderCostLowerOk(full) && armL.costPending && armL.costAsk == 2 && armL.costTaken == 3 && armL.pos == LadderPos{},
                          L"ladder (P756): the cost ask is not lowered at the half / level 1 / rung 2 / pending / dead / nothing taken; arm: at full + clean -> ask lowered one code (pending)",
                          std::format(L"blocked {} half pending {} ask {}; arm ok {} pending {} ask {} taken {}", blocked, halfL.costPending, halfL.costAsk, LadderCostLowerOk(full), armL.costPending, armL.costAsk, armL.costTaken));
                    const LadderCtl landed = LadderCtlTick(armL, 2, 250.0, { false, false, true }), gave = LadderCtlTick(armL, 2, kCostPendingMaxMs, {});   // P787: a timeout (a same graph now lands)
                    check(!landed.costPending && landed.costTaken == 2 && landed.costAsk == 2 && !landed.costDead && LadderCostLowerOk(landed)
                          && !gave.costPending && gave.costAsk == 3 && gave.costTaken == 3 && !gave.costDead && gave.lowerDead && !LadderCostLowerOk(gave) && LadderCostLower(gave).costAsk == 3,
                          L"ladder (P756/P764): taken 3 -> ask 2 -> landed taken 2 (may lower again); a give-up keeps code 3 running, no re-ask, lowering dead (the rung itself alive)",
                          std::format(L"landed pending {} taken {} ask {}; gave pending {} ask {} taken {} dead {} lowerDead {}", landed.costPending, landed.costTaken, landed.costAsk, gave.costPending, gave.costAsk, gave.costTaken, gave.costDead, gave.lowerDead));
                    // P764 (orchestrator 12-06): a failed lowering must not take away the upscaler step-down. The real chain: give-up ->
                    // memory -> new graph -> re-seed -> overload (no fast model, a half available, Auto's cheaper code 4)
                    {
                        const LadderCostMem gm = LadderCostMemOf(gave, {}, 30);
                        const LadderCtl rs = LadderCtlReseed(LadderCtlNewGraph(), gm);
                        const RungAvail av{ false, 4, 4 };
                        const LadderCtl dn = LadderCtlDown(rs, av, false);
                        LadderCtl rsDead = rs; rsDead.costDead = true; const LadderCtl dnDead = LadderCtlDown(rsDead, av, false);   // arm: the old rung-wide dead
                        check(rs.lowerDead && !rs.costDead && dn.costPending && dn.costAsk == 4 && dn.costAsk > dn.costTaken && dn.pos == rs.pos
                              && !dnDead.costPending && !(dnDead.pos == rsDead.pos),
                              L"ladder (P764): a failed lowering -> a later overload still asks a cheaper upscaler code before any frame-rate step (across a new graph); arm: a dead cost rung takes the next rung",
                              std::format(L"reseed lowerDead {} dead {}; down pending {} ask {} taken {} pos kept {}; arm pending {} pos moved {}", rs.lowerDead, rs.costDead, dn.costPending, dn.costAsk, dn.costTaken, dn.pos == rs.pos, dnDead.costPending, !(dnDead.pos == rsDead.pos)));
                        const LadderCostMem clr2 = LadderCostMemFor(gm, true);
                        const LadderCtl rsSrc = LadderCtlReseed(LadderCtlNewGraph(), clr2);
                        LadderCtl after = rsSrc; after.costAsk = 3; after.costTaken = 3;   // the same taken code on the new source
                        // a down ask that later lands keeps the lowering blocked (lowerDead survives a landing); still no lowering
                        const LadderCtl dnLand = LadderCtlTick(dn, 2, 250.0, { false, false, true });
                        check(!LadderCostLowerOk(rs) && !LadderCostLowerOk(LadderCtlReseed(LadderCtlNewGraph(), LadderCostMemFor(gm, false)))
                              && dnLand.costTaken == 4 && dnLand.lowerDead && !LadderCostLowerOk(dnLand) && LadderCostLower(dnLand).costAsk == 4
                              && !clr2.lowerDead && !rsSrc.lowerDead && LadderCostLowerOk(after) && LadderCostLower(after).costAsk == 2,
                              L"ladder (P764/P773): a failed lowering -> no new lowering before its retry time (after a re-seed and after a later down ask landed); arm: a source change clears it -> lowering again",
                              std::format(L"reseed ok {}; landed taken {} lowerDead {} ok {}; source change lowerDead {} ok {}", LadderCostLowerOk(rs), dnLand.costTaken, dnLand.lowerDead, LadderCostLowerOk(dnLand), rsSrc.lowerDead, LadderCostLowerOk(after)));
                        const LadderCostEnd eFail = LadderCostEnded(armL, gave), eLow = LadderCostEnded(armL, landed), eDown = LadderCostEnded(dn, dnLand);
                        LadderCtl dnD = dn; const LadderCtl dnGave = LadderCtlTick(dnD, 2, 250.0, { false, true, false });
                        const LadderCostEnd eDownGave = LadderCostEnded(dn, dnGave), eNone = LadderCostEnded(rs, rs);
                        check(eFail.gaveUp && !eFail.landed && eLow.landed && !eLow.gaveUp && eDown.landed && !eDown.gaveUp && eDownGave.gaveUp && dnGave.costDead && !eDownGave.landed && !eNone.landed && !eNone.gaveUp,
                              L"ladder (P764): the cost ask's end: a failed lowering reads as gave up (not landed); a down ask landing with lowering already dead reads as landed; a down give-up sets the rung dead",
                              std::format(L"fail {}/{} lower-landed {}/{} down-landed {}/{} down-gave {}/{} dead {} none {}/{}", eFail.landed, eFail.gaveUp, eLow.landed, eLow.gaveUp, eDown.landed, eDown.gaveUp, eDownGave.landed, eDownGave.gaveUp, dnGave.costDead, eNone.landed, eNone.gaveUp));
                        // P773 (orchestrator 12-06): the failed lowering's timed retry: 30 s, doubling per further failure on the source,
                        // the timer survives a new graph, a source change clears count + timer. Arm: the P764 lifetime (no timer) never lowers
                        {
                            auto run = [](LadderCtl c, double ms, double base = kCostLowerRetryMs) { for (double t = 0.0; t < ms; t += 250.0) c = LadderCtlTick(c, 2, 250.0, {}, base); return c; };
                            const LadderCtl b1 = run(gave, kCostLowerRetryMs - 250.0), a1 = run(gave, kCostLowerRetryMs);
                            const LadderCtl lo2 = LadderCostLower(a1), f2 = LadderCtlTick(lo2, 2, kCostPendingMaxMs, {});
                            const LadderCtl b2 = run(f2, 2.0 * kCostLowerRetryMs - 250.0), a2 = run(f2, 2.0 * kCostLowerRetryMs);
                            const LadderCtl rsT = LadderCtlReseed(LadderCtlNewGraph(), LadderCostMemOf(run(f2, kCostLowerRetryMs), {}, 31));
                            const LadderCtl rsTa = run(rsT, kCostLowerRetryMs);
                            LadderCtl srcN = LadderCtlReseed(LadderCtlNewGraph(), LadderCostMemFor(LadderCostMemOf(f2, {}, 31), true)); srcN.costAsk = 3; srcN.costTaken = 3;
                            const LadderCtl f3 = LadderCtlTick(LadderCostLower(srcN), 2, kCostPendingMaxMs, {});
                            const LadderCtl armG = LadderCtlTick(armL, 2, kCostPendingMaxMs, {}, 1e300), armRun = run(armG, 64.0 * kCostLowerRetryMs, 1e300);
                            const bool clampOk = LadderCostLowerRetryMs(7) == 64.0 * kCostLowerRetryMs && LadderCostLowerRetryMs(1000) == LadderCostLowerRetryMs(7) && LadderCostLowerRetryMs(1) == kCostLowerRetryMs;
                            check(gave.lowerFails == 1 && gave.lowerRetryMs == kCostLowerRetryMs && !LadderCostLowerOk(b1) && LadderCostLowerOk(a1) && lo2.costPending && lo2.costAsk == 2
                                  && LadderCostEnded(lo2, f2).gaveUp && f2.lowerFails == 2 && f2.lowerRetryMs == 2.0 * kCostLowerRetryMs && !LadderCostLowerOk(b2) && LadderCostLowerOk(a2)
                                  && rsT.lowerDead && rsT.lowerFails == 2 && !LadderCostLowerOk(rsT) && LadderCostLowerOk(rsTa)
                                  && srcN.lowerFails == 0 && !srcN.lowerDead && LadderCostLowerOk(srcN) && f3.lowerFails == 1 && f3.lowerRetryMs == kCostLowerRetryMs
                                  && clampOk && armG.lowerDead && !LadderCostLowerOk(armRun),
                                  L"ladder (P773): a failed lowering retries after 30 s, the next failure on the source waits 60 s (exponent clamped), the timer survives a new graph, a source change clears it; arm: the P764 source lifetime never retries",
                                  std::format(L"fails {} retry {}; 29.75s ok {} 30s ok {}; 2nd fails {} retry {} 59.75s ok {} 60s ok {}; reseed dead {} ok {} -> {}; src fails {} ok {} 3rd->{}; clamp {}; arm ok {}",
                                              gave.lowerFails, gave.lowerRetryMs, LadderCostLowerOk(b1), LadderCostLowerOk(a1), f2.lowerFails, f2.lowerRetryMs, LadderCostLowerOk(b2), LadderCostLowerOk(a2),
                                              rsT.lowerDead, LadderCostLowerOk(rsT), LadderCostLowerOk(rsTa), srcN.lowerFails, LadderCostLowerOk(srcN), f3.lowerFails, clampOk, LadderCostLowerOk(armRun)));
                        }
                        // P773 (D1): a cost give-up starts the after-landing hold. MODEL of the filter wiring (the real helpers): a lowering
                        // (ask 2, taken 3) gives up; Auto's published code was computed above the pending ask (= 3 = taken: LadderAvailNow zeroes it)
                        {
                            const uint32_t ser = 7, pubFor = 7;   // Auto had republished for the last landing
                            const uint32_t serNew = LadderCostEndHolds(eFail) ? ser + 1 : ser;
                            const RungAvail stale{ false, 4, 3 }, repub{ false, 4, 4 };   // no fast model, a half; the stale code 3 / Auto's republished code 4
                            const bool held = LadderPostLandHeld(false, serNew, pubFor, 20.0), heldRep = LadderPostLandHeld(false, serNew, serNew, 60.0);
                            const bool heldOld = LadderPostLandHeld(false, ser, pubFor, 20.0), heldBack = LadderPostLandHeld(true, serNew, pubFor, 20.0);
                            const LadderCtl dRep = LadderCtlDown(gave, repub, false), dStale = LadderCtlDown(gave, stale, false);
                            check(LadderCostEndHolds(eFail) && LadderCostEndHolds(eDownGave) && !LadderCostEndHolds(eLow) && !LadderCostEndHolds(eNone)
                                  && held && !heldRep && dRep.costPending && dRep.costAsk == 4 && dRep.pos == gave.pos
                                  && !heldOld && !dStale.costPending && !(dStale.pos == gave.pos) && !heldBack,
                                  L"ladder (P773): a cost give-up holds every rung until Auto republished (or 1 s), then the cheaper code is asked first (pos kept); arms: no hold (P764 wiring) -> the stale code takes a frame-rate rung; backstop steps",
                                  std::format(L"holds fail {} down {} landed {} none {}; held {} after-repub {}; repub ask {} pending {} pos kept {}; old held {} stale pos moved {}; backstop held {}",
                                              LadderCostEndHolds(eFail), LadderCostEndHolds(eDownGave), LadderCostEndHolds(eLow), LadderCostEndHolds(eNone), held, heldRep, dRep.costAsk, dRep.costPending, dRep.pos == gave.pos, heldOld, !(dStale.pos == gave.pos), heldBack));
                            const bool wDrop = AutoTickWakes(1, 1, 2, 2, 3, 4), wNone = AutoTickWakes(1, 1, 2, 2, 3, 3), wOld = AutoTickWakes(1, 1, 2, 2), wLad = AutoTickWakes(1, 1, 2, 3, 3, 3);
                            check(wDrop && !wNone && !wOld && wLad,
                                  L"ladder (P773): a P765 plan drop wakes Auto's tick at once (arm: no drop -> the 1 s tick); a landing / give-up still wakes it",
                                  std::format(L"drop {} none {} old-form {} landing {}", wDrop, wNone, wOld, wLad));
                        }
                        // P787 (a): a lowering with nothing dearer to build (same graph) lands at once: taken = ask, no retry timer, no dead
                        // bit, no hold. Arms: a DOWN ask's same graph still gives up (costDead); a lowering's timeout is still a failure
                        {
                            const LadderCostSig sameS{ false, true, false };
                            const LadderCtl ls = LadderCtlTick(armL, 2, 250.0, sameS);
                            const LadderCostEnd eS = LadderCostEnded(armL, ls);
                            LadderCtl t3; t3.costAsk = 3; t3.costTaken = 3;
                            const LadderCtl dAsk = LadderCtlDown(t3, { false, 4, 4 }, false), dSame = LadderCtlTick(dAsk, 2, 250.0, sameS);
                            const LadderCtl lTo = LadderCtlTick(armL, 2, kCostPendingMaxMs, {});
                            check(!ls.costPending && ls.costTaken == 2 && ls.costAsk == 2 && !ls.lowerDead && ls.lowerFails == 0 && ls.lowerRetryMs == 0.0 && !ls.costDead
                                  && eS.landed && !eS.gaveUp && !LadderCostEndHolds(eS) && LadderCostLowerSame(armL, sameS)
                                  && dAsk.costPending && dAsk.costAsk == 4 && !LadderCostLowerSame(dAsk, sameS) && dSame.costDead && dSame.costAsk == 3 && LadderCostEnded(dAsk, dSame).gaveUp
                                  && lTo.lowerDead && lTo.lowerFails == 1 && LadderCostEnded(armL, lTo).gaveUp,
                                  L"ladder (P787): a lowering whose dearer code plans the running graph lands at once (taken 2, no timer, no hold); arms: a down ask's same graph gives up (dead), a lowering's timeout still fails",
                                  std::format(L"same: pending {} taken {} ask {} lowerDead {} fails {} landed {} gaveUp {} holds {}; down: dead {} ask {}; timeout: lowerDead {} fails {}",
                                              ls.costPending, ls.costTaken, ls.costAsk, ls.lowerDead, ls.lowerFails, eS.landed, eS.gaveUp, LadderCostEndHolds(eS), dSame.costDead, dSame.costAsk, lTo.lowerDead, lTo.lowerFails));
                            // through LadderTickTop with a real word + Auto's seen: costSame set, the lowering lands (the filter's no-rebuild line);
                            // arm: a down ask under the same seen gives up (costSame set, not landed)
                            LadderWord wl; wl.epoch = 20; wl.costAsk = 2; wl.costPending = true;
                            LadderCostMem ml; ml.ask = 2; ml.pending = true; ml.taken = 3; ml.askEpoch = 20;
                            const uint64_t sl = LadderPack(wl);
                            const LadderTickTopOut tl = LadderTickTop(LadderCtlReseed({}, ml), ml, false, sl, sl, 0, false, { 20, 2, true, false }, false, 2, 250.0);
                            LadderWord wd = wl; wd.costAsk = 4; LadderCostMem md = ml; md.ask = 4;
                            const uint64_t sd = LadderPack(wd);
                            const LadderTickTopOut td = LadderTickTop(LadderCtlReseed({}, md), md, false, sd, sd, 0, false, { 20, 4, true, false }, false, 2, 250.0);
                            const LadderCostEnd etl = LadderCostEnded(tl.was, tl.nc), etd = LadderCostEnded(td.was, td.nc);
                            check(tl.costSame && etl.landed && tl.nc.costTaken == 2 && tl.nc.costAsk == 2 && !tl.nc.lowerDead && tl.publish
                                  && td.costSame && etd.gaveUp && !etd.landed && td.nc.costDead && td.nc.deadFails == 1,
                                  L"ladder (P787): through the tick top: a same-graph lowering lands (costSame, taken 2, republished); arm: a down ask's same graph gives up (dead, failure 1)",
                                  std::format(L"lower: same {} landed {} taken {} ask {} lowerDead {} publish {}; down: same {} gaveUp {} dead {} fails {}",
                                              tl.costSame, etl.landed, tl.nc.costTaken, tl.nc.costAsk, tl.nc.lowerDead, tl.publish, td.costSame, etd.gaveUp, td.nc.costDead, td.nc.deadFails));
                        }
                        // P795 (orchestrator 12-06): "nothing dearer to build" is judged BEFORE Auto's holds. A lowering whose dearer plan is only
                        // HELD back (seen same + held) does not land: it waits pending at full (no timer, no failure, no dead bit), also when the
                        // epoch moved; the arm without held lands (P787). A down ask's held same graph still gives up
                        {
                            const LadderCostSig heldS{ false, true, false, true }, unheldS{ false, true, false, false };
                            LadderCtl h = armL; for (int i = 0; i < 80; ++i) h = LadderCtlTick(h, 2, 250.0, heldS);   // 20 s held
                            const LadderCtl sameArm = LadderCtlTick(armL, 2, 250.0, unheldS);
                            const LadderCtl hMoved = LadderCtlTick(armL, 2, 250.0, { true, false, true, true }), mArm = LadderCtlTick(armL, 2, 250.0, { true, false, true, false });
                            LadderCtl t3; t3.costAsk = 3; t3.costTaken = 3;
                            const LadderCtl dAsk = LadderCtlDown(t3, { false, 4, 4 }, false), dHeld = LadderCtlTick(dAsk, 2, 250.0, heldS);
                            const LadderCostEnd eH = LadderCostEnded(armL, h);
                            check(h.costPending && h.costHeld && h.costPendingMs == 0.0 && h.costAsk == 2 && h.costTaken == 3 && !h.lowerDead && h.lowerFails == 0 && !h.costDead
                                  && !eH.landed && !eH.gaveUp && !eH.withdrawn && LadderCostLowerHeld(armL, heldS) && !LadderCostLowerSame(armL, heldS)
                                  && !sameArm.costPending && sameArm.costTaken == 2
                                  && hMoved.costPending && hMoved.costHeld && hMoved.costTaken == 3 && !mArm.costPending && mArm.costTaken == 2
                                  && dHeld.costDead && !dHeld.costPending && dHeld.costAsk == 3 && !dHeld.costHeld,
                                  L"ladder (P795): a lowering whose dearer plan Auto only HOLDS back waits pending (20 s: no timer, no failure, taken 3), an epoch move too; arms: unheld lands, a down ask gives up",
                                  std::format(L"held: pending {} held {} ms {} ask {} taken {} lowerDead {} fails {}; unheld: taken {}; moved: pending {} arm taken {}; down: dead {} ask {}",
                                              h.costPending, h.costHeld, h.costPendingMs, h.costAsk, h.costTaken, h.lowerDead, h.lowerFails, sameArm.costTaken, hMoved.costPending, mArm.costTaken, dHeld.costDead, dHeld.costAsk));
                            // the hold ends: Auto applies under the still-pending ask (swap opened, then landed) -> taken 2, one code (never 0 / 1)
                            LadderCtl e = h; for (int i = 0; i < 20; ++i) e = LadderCtlTick(e, 2, 250.0, { true, false, false, false });
                            const LadderCtl eL = LadderCtlTick(e, 2, 250.0, { false, false, true, false });
                            // a bad window while held: no step hold; LadderCtlDown withdraws only (no ask, no step), the next bad window asks fresh;
                            // arm: an unheld pending lowering still holds the step. Off full (the backstop) the tick withdraws it, no failure
                            const LadderCtl unh = LadderCtlTick(armL, 2, 250.0, {});
                            const LadderCtl w1 = LadderCtlDown(h, { false, 4, 4 }, false), w2 = LadderCtlDown(w1, { false, 4, 4 }, false);
                            const LadderCostEnd eW = LadderCostEnded(h, w1);
                            const LadderCtl bs = LadderCtlDown(h, {}, true), bsT = LadderCtlTick(bs, 2, 250.0, heldS);
                            check(e.costPending && !e.costHeld && e.costPendingMs == 5000.0 && eL.costTaken == 2 && !eL.costPending && LadderCostEnded(e, eL).landed
                                  && !LadderStepHeld(h, false) && LadderStepHeld(unh, false)
                                  && !w1.costPending && w1.costAsk == 3 && w1.costTaken == 3 && w1.costWithdrawn && w1.pos == h.pos && w1.lowerFails == 0 && !w1.lowerDead
                                  && eW.withdrawn && !eW.landed && !eW.gaveUp && LadderCostEndHolds(eW)
                                  && w2.costPending && w2.costAsk == 4 && LadderCostAskedNow(w1, w2) && w2.pos == h.pos
                                  && bs.pos.level > 0 && !bsT.costPending && bsT.costAsk == 3 && bsT.costWithdrawn && bsT.lowerFails == 0 && LadderCostEnded(bs, bsT).withdrawn,
                                  L"ladder (P795): the hold ends -> swap, landed at code 2 (one code); a bad window while held withdraws it (no failure, P773 hold), the next asks code 4; arm: unheld holds the step; off full the tick withdraws",
                                  std::format(L"end: pending {} ms {} taken {}; held step {} unheld step {}; w1 pending {} ask {} withdrawn {}; w2 ask {} fresh {}; bs level {} pending {} withdrawn {}",
                                              e.costPending, e.costPendingMs, eL.costTaken, LadderStepHeld(h, false), LadderStepHeld(unh, false), w1.costPending, w1.costAsk, w1.costWithdrawn,
                                              w2.costAsk, LadderCostAskedNow(w1, w2), bs.pos.level, bsT.costPending, bsT.costWithdrawn));
                            // through LadderTickTop with a real word + Auto's held seen: costHeld, still pending, nothing to republish; after an epoch
                            // move (a new graph) still held; arm: the same seen without held lands. Seen pack round trip + the plan-differs take-back
                            LadderWord wh; wh.epoch = 20; wh.costAsk = 2; wh.costPending = true;
                            LadderCostMem mh; mh.ask = 2; mh.pending = true; mh.taken = 3; mh.askEpoch = 20;
                            const uint64_t shw = LadderPack(wh);
                            const LadderTickTopOut th = LadderTickTop(LadderCtlReseed({}, mh), mh, false, shw, shw, 0, false, { 20, 2, true, false, true }, false, 2, 250.0);
                            LadderWord wm = wh; wm.epoch = 21; const uint64_t smw = LadderPack(wm);
                            const LadderTickTopOut tm = LadderTickTop(LadderCtlReseed({}, mh), mh, false, shw, smw, 0, false, { 21, 2, true, false, true }, false, 2, 250.0);
                            const LadderTickTopOut ta = LadderTickTop(LadderCtlReseed({}, mh), mh, false, shw, smw, 0, false, { 21, 2, true, false, false }, false, 2, 250.0);
                            const LadderCostSeen rt = LadderCostSeenUnpack(LadderCostSeenPack({ 7, 7, true, true, true })), un = LadderCostSeenUnheld(rt), un2 = LadderCostSeenUnheld({ 7, 7, true, true, false });
                            check(th.costHeld && th.nc.costHeld && th.nc.costPending && th.nc.costAsk == 2 && !th.publish && !LadderCostEnded(th.was, th.nc).landed
                                  && tm.reset && tm.costHeld && tm.nc.costPending && tm.nc.costTaken == 3 && !ta.costHeld && !ta.nc.costPending && ta.nc.costTaken == 2
                                  && rt.epoch == 7 && rt.code == 7 && rt.same && rt.applied && rt.held && !un.held && !un.same && un.applied && un2.same
                                  && LadderCostHeldNow(true, false) && !LadderCostHeldNow(true, true) && !LadderCostHeldNow(false, false),
                                  L"ladder (P795): through the tick top: a held seen keeps the lowering pending (no republish), after an epoch move too; arm: unheld lands; seen held bit round trip",
                                  std::format(L"held {} pending {} publish {}; moved reset {} held {} pending {}; arm held {} taken {}; rt held {} un same {} un2 same {}",
                                              th.costHeld, th.nc.costPending, th.publish, tm.reset, tm.costHeld, tm.nc.costPending, ta.costHeld, ta.nc.costTaken, rt.held, un.same, un2.same));
                        }
                        // P809 (orchestrator 12-06): a held lowering whose hold ends with no input lands as the lowered-ask input (no 10 s / 20 s gates)
                        {
                            const bool on = LadderHeldEndBypass(3, 3, true, true, false, false);
                            const bool off = LadderHeldEndBypass(0, 3, true, true, false, false), other = LadderHeldEndBypass(4, 3, true, true, false, false),
                                       notPend = LadderHeldEndBypass(3, 3, false, true, false, false), same = LadderHeldEndBypass(3, 3, true, false, false, false),
                                       input = LadderHeldEndBypass(3, 3, true, true, true, false), latched = LadderHeldEndBypass(3, 3, true, true, false, true);
                            check(on && !off && !other && !notPend && !same && !input && !latched,
                                  L"ladder (P809): a held lowering's hold ends with no input -> it bypasses the measured-cost gates; arms: nothing held (bypass off), another ask, not pending, same plan, an input, the swap latch",
                                  std::format(L"on {} off {} other {} notPend {} same {} input {} latched {}", on, off, other, notPend, same, input, latched));
                        }
                        // P787 (b): a DOWN give-up (costDead) left the cap at the taken code for the whole source (no lowering, no down ask).
                        // Now the same timed retry: through LadderTickTop with the memory remembered every tick (as LadCostRemember)
                        {
                            LadderCtl t2; t2.costAsk = 2; t2.costTaken = 2;
                            const LadderCtl g1 = LadderCtlTick(LadderCtlDown(t2, { false, 4, 3 }, false), 2, kCostPendingMaxMs, {});   // down ask 3 times out
                            LadderWord w; w.epoch = 20; w.costAsk = 2;
                            const uint64_t s = LadderPack(w);
                            auto runTop = [&](LadderCtl c, int ticks) {
                                LadderCostMem m = LadderCostMemOf(c, {}, 20);
                                for (int i = 0; i < ticks; ++i) { const LadderTickTopOut o = LadderTickTop(c, m, false, s, s, 0, false, {}, false, 2, 250.0); c = o.nc; m = LadderCostMemOf(c, o.mem, 20); }
                                return c;
                            };
                            const LadderCtl b1 = runTop(g1, 119), a1 = runTop(g1, 120);
                            const LadderCtl dB = LadderCtlDown(b1, { false, 4, 3 }, false), dA = LadderCtlDown(a1, { false, 4, 3 }, false);
                            const LadderCtl g2 = LadderCtlTick(dA, 2, 250.0, { false, true, false });   // the re-ask finds nothing cheaper again
                            const LadderCtl b2 = runTop(g2, 239), a2 = runTop(g2, 240);
                            const LadderCtl rsT = LadderCtlReseed(LadderCtlNewGraph(), LadderCostMemOf(g2, {}, 21));
                            const LadderCtl src = LadderCtlReseed(LadderCtlNewGraph(), LadderCostMemFor(LadderCostMemOf(g2, {}, 21), true));
                            LadderCtl armG = LadderCtlTick(LadderCtlDown(t2, { false, 4, 3 }, false), 2, kCostPendingMaxMs, {}, 1e300);
                            for (int i = 0; i < 64 * 120; ++i) armG = LadderCtlTick(armG, 2, 250.0, {}, 1e300);
                            check(g1.costDead && g1.deadFails == 1 && g1.deadRetryMs == kCostLowerRetryMs && g1.costAsk == 2 && LadderCostEnded(LadderCtlDown(t2, { false, 4, 3 }, false), g1).gaveUp
                                  && b1.costDead && !LadderCostLowerOk(b1) && !dB.costPending && !a1.costDead && LadderCostLowerOk(a1) && LadderCostLower(a1).costAsk == 1
                                  && dA.costPending && dA.costAsk == 3 && dA.pos == a1.pos
                                  && g2.costDead && g2.deadFails == 2 && g2.deadRetryMs == 2.0 * kCostLowerRetryMs && b2.costDead && !LadderCostLowerOk(b2) && LadderCostLowerOk(a2)
                                  && rsT.costDead && rsT.deadFails == 2 && rsT.deadRetryMs == g2.deadRetryMs && !src.costDead && src.deadFails == 0 && src.deadRetryMs == 0.0
                                  && armG.costDead && !LadderCostLowerOk(armG) && armG.costTaken == 2,
                                  L"ladder (P787): a down give-up retries after 30 s (no lowering, no down ask before; both after), the next failure waits 60 s, kept across the tick top's re-seed and a new graph, a source change clears; arm: the old source lifetime keeps code 2 for good",
                                  std::format(L"g1 dead {} fails {} retry {}; 29.75s dead {} ok {} ask {}; 30s dead {} ok {} ask {} {}; g2 fails {} retry {}; 59.75s ok {} 60s ok {}; reseed {} {}; src dead {} fails {}; arm dead {} ok {}",
                                              g1.costDead, g1.deadFails, g1.deadRetryMs, b1.costDead, LadderCostLowerOk(b1), dB.costPending, a1.costDead, LadderCostLowerOk(a1), dA.costPending, dA.costAsk,
                                              g2.deadFails, g2.deadRetryMs, LadderCostLowerOk(b2), LadderCostLowerOk(a2), rsT.costDead, rsT.deadFails, src.costDead, src.deadFails, armG.costDead, LadderCostLowerOk(armG)));
                        }
                    }
                    LadderCtl one; one.costAsk = 1; one.costTaken = 1; const LadderCtl clr = LadderCostLower(one);
                    const int w0 = LadderCostLowerWins(one, 0), w1 = LadderCostLowerWins(one, 1);
                    check(clr.costAsk == 0 && clr.costTaken == 0 && !clr.costPending && !clr.costDead && !LadderCostLowerOk(clr) && w0 == LadderHalfUpWins(one) && w1 > w0,
                          L"ladder (P756): taken 1 -> the memory clears (ask 0, nothing pending: Auto plans uncapped through its own path); a re-ask soon after a lowering damps the next (more clean windows)",
                          std::format(L"ask {} taken {} pending {} dead {}; wins {} -> {}", clr.costAsk, clr.costTaken, clr.costPending, clr.costDead, w0, w1));
                    const bool inLow = LadderAskInput(2, 3, true), inUp = LadderAskInput(3, 0, true), inFall = LadderAskInput(3, 2, false), inSame = LadderAskInput(3, 3, true), inClr = LadderAskInput(0, 1, false);
                    check(inLow && inUp && !inFall && !inSame && !inClr,
                          L"ladder (P756): the cost ask is an Auto input only while pending and moved (lowered / raised); a fall back, a clear or no move follows silently",
                          std::format(L"lowered {} raised {} fallback {} same {} clear {}", inLow, inUp, inFall, inSame, inClr));
                    // AutoUpgradeHeldLadder(up, inputs, capOnly, rung2OrHalf, offFull): the P501 / P667 cases unchanged at full
                    const bool hOld1 = AutoUpgradeHeldLadder(true, false, false, true, false), hOld2 = !AutoUpgradeHeldLadder(true, true, true, true, false),
                               hOld3 = !AutoUpgradeHeldLadder(true, false, false, false, false), hOff = AutoUpgradeHeldLadder(true, false, false, false, true),
                               hCap = AutoUpgradeHeldLadder(true, true, true, false, true), hUser = !AutoUpgradeHeldLadder(true, true, false, false, true),
                               hDown = !AutoUpgradeHeldLadder(false, false, false, true, true);
                    check(hOld1 && hOld2 && hOld3 && hOff && hCap && hUser && hDown,
                          L"ladder (P756): Auto holds an upgrade off full (level > 0) and a cap-only input does not bypass it there; arms: other inputs / at full / not an upgrade -> not held",
                          std::format(L"rung2 {} lift-at-full {} full {} off {} cap-only-off {} user {} down {}", hOld1, hOld2, hOld3, hOff, hCap, hUser, hDown));
                }
            }
            {   // P733: the five switch rows through LadderTickTop (each with a flipping arm), plus the stuck-swap row
                LadderWord w0; w0.epoch = 20; w0.costAsk = 4; w0.costPending = true;
                LadderCostMem m; m.ask = 4; m.pending = true; m.pendingMs = 500.0; m.askEpoch = 20;
                const LadderCtl ctl = LadderCtlReseed({}, m);
                const uint64_t seen = LadderPack(w0);
                // (1a) asked -> landed, swap landing: new graph keepCost + Auto's seen {new epoch, code, same}; arm: a seen of the ask epoch -> still pending
                std::atomic<uint64_t> wk{ seen }; LadderWordNewGraph(wk, 0, true); const uint64_t nk = wk.load();
                const LadderTickTopOut sl = LadderTickTop(ctl, m, true, seen, nk, 0, false, { 21, 4, true, false }, false, 2, 250.0);
                const LadderTickTopOut so = LadderTickTop(ctl, m, true, seen, nk, 0, false, { 20, 4, true, false }, false, 2, 250.0);
                check(sl.reset && !sl.nc.costPending && !sl.nc.costDead && sl.nc.costTaken == 4 && sl.nc.costAsk == 4 && sl.publish && so.nc.costPending && !so.nc.costDead,
                      L"ladder (P733 switch 1a): asked -> landed on the swap landing (new graph keeps the ask, Auto's seen on the new epoch lands it, taken 4); arm: a seen of the ask epoch -> still pending",
                      std::format(L"reset {} pending {} dead {} taken {} ask {} publish {} | arm pending {} dead {}", sl.reset, sl.nc.costPending, sl.nc.costDead, sl.nc.costTaken, sl.nc.costAsk, sl.publish, so.nc.costPending, so.nc.costDead));
                // (1b) live landing: epoch only (no reset; the ctl keeps halfDead); arm: a stale seen -> still pending; a new graph instead -> reset
                LadderCtl ctlH = ctl; ctlH.halfDead = true;
                std::atomic<uint64_t> we{ seen }; std::atomic<uint32_t> mk{ 0 }; LadderWordEpochOnly(we, mk); const uint64_t ne = we.load();
                const LadderTickTopOut ll = LadderTickTop(ctlH, m, false, seen, ne, mk.load(), false, { 21, 4, true, false }, false, 2, 250.0);
                const LadderTickTopOut lo = LadderTickTop(ctlH, m, false, seen, ne, mk.load(), false, { 20, 4, true, false }, false, 2, 250.0);
                const LadderTickTopOut lg = LadderTickTop(ctlH, m, false, seen, nk, 0, false, { 21, 4, true, false }, false, 2, 250.0);
                check(!ll.reset && ll.nc.halfDead && !ll.nc.costPending && ll.nc.costTaken == 4 && ll.nc.costAsk == 4 && lo.nc.costPending && lg.reset && !lg.nc.halfDead,
                      L"ladder (P733 switch 1b): asked -> landed on the live landing (epoch only: no reset, halfDead kept, taken 4); arms: stale seen -> pending; a new graph -> reset",
                      std::format(L"reset {} halfDead {} pending {} taken {} | arm pending {} | graph reset {} halfDead {}", ll.reset, ll.nc.halfDead, ll.nc.costPending, ll.nc.costTaken, lo.nc.costPending, lg.reset, lg.nc.halfDead));
                // (2) same graph -> gave up (Auto's plan under the ask = the running graph, no swap open); arm: a swap open -> wait
                const LadderTickTopOut sg = LadderTickTop(ctl, m, false, seen, seen, 0, false, { 20, 4, true, false }, false, 2, 250.0);
                const LadderTickTopOut sw = LadderTickTop(ctl, m, false, seen, seen, 0, false, { 20, 4, true, false }, true, 2, 250.0);
                check(!sg.nc.costPending && sg.nc.costDead && sg.nc.costAsk == sg.nc.costTaken && sg.nc.costAsk == 0 && sg.publish && sw.nc.costPending && !sw.nc.costDead,
                      L"ladder (P733 switch 2): same graph -> gave up (dead, ask = taken 0, republished); arm: a swap open -> still waiting",
                      std::format(L"pending {} dead {} ask {} taken {} publish {} | arm pending {} dead {}", sg.nc.costPending, sg.nc.costDead, sg.nc.costAsk, sg.nc.costTaken, sg.publish, sw.nc.costPending, sw.nc.costDead));
                // (3) timeout -> gave up: kCostPendingMaxMs with no swap, kCostSwapMaxMs with one open; arms: just under each -> wait
                LadderCostMem m10 = m; m10.pendingMs = kCostPendingMaxMs - 200.0;
                LadderCostMem m30 = m; m30.pendingMs = kCostSwapMaxMs - 200.0;
                const LadderTickTopOut t10 = LadderTickTop(LadderCtlReseed({}, m10), m10, false, seen, seen, 0, false, {}, false, 2, 250.0);
                const LadderTickTopOut u10 = LadderTickTop(LadderCtlReseed({}, m10), m10, false, seen, seen, 0, false, {}, false, 2, 100.0);
                const LadderTickTopOut s10 = LadderTickTop(LadderCtlReseed({}, m10), m10, false, seen, seen, 0, false, {}, true, 2, 250.0);
                const LadderTickTopOut t30 = LadderTickTop(LadderCtlReseed({}, m30), m30, false, seen, seen, 0, false, {}, true, 2, 250.0);
                const LadderTickTopOut u30 = LadderTickTop(LadderCtlReseed({}, m30), m30, false, seen, seen, 0, false, {}, true, 2, 100.0);
                check(t10.nc.costDead && !t10.nc.costPending && t10.nc.costAsk == t10.nc.costTaken && t10.publish && u10.nc.costPending && s10.nc.costPending
                      && t30.nc.costDead && !t30.nc.costPending && t30.nc.costAsk == t30.nc.costTaken && t30.publish && u30.nc.costPending,
                      L"ladder (P733 switch 3): timeout -> gave up at 10 s with no swap, 30 s with one open (dead, ask = taken, republished); arms: just under each, or 10 s with a swap open -> wait",
                      std::format(L"10s dead {} pending {} publish {} | under {} swap {} | 30s dead {} pending {} publish {} | under {}", t10.nc.costDead, t10.nc.costPending, t10.publish, u10.nc.costPending, s10.nc.costPending, t30.nc.costDead, t30.nc.costPending, t30.publish, u30.nc.costPending));
                // (4) landing keeps the cap over the next tick (the filter's memory step LadderCostMemOf, the word republished: ask 4, not pending);
                // arm: a word that lost the ask -> republish
                const LadderCostMem m2 = LadderCostMemOf(sl.nc, sl.mem, 21);
                LadderWord w1; w1.epoch = 21; w1.costAsk = 4; w1.costPending = false;
                LadderWord w1c = w1; w1c.costAsk = 0;
                const LadderTickTopOut k2 = LadderTickTop(sl.nc, m2, false, LadderPack(w1), LadderPack(w1), 0, false, { 21, 4, true, false }, false, 2, 250.0);
                const LadderTickTopOut k2c = LadderTickTop(sl.nc, m2, false, LadderPack(w1c), LadderPack(w1c), 0, false, { 21, 4, true, false }, false, 2, 250.0);
                check(!k2.reset && k2.nc.costAsk == 4 && k2.nc.costTaken == 4 && !k2.nc.costPending && !k2.nc.costDead && !k2.publish && LadderAvailNow(k2.nc, { false, 0, 4 }).cost == 0 && k2c.publish,
                      L"ladder (P733 switch 4): the landing keeps the cap over the next tick (ask 4, taken 4, nothing to republish, no re-ask of 4); arm: a word without the ask -> republish",
                      std::format(L"reset {} ask {} taken {} pending {} dead {} publish {} | arm publish {}", k2.reset, k2.nc.costAsk, k2.nc.costTaken, k2.nc.costPending, k2.nc.costDead, k2.publish, k2c.publish));
                // (5) a source change clears (memory 0, the ask republished as 0); arm: no change keeps ask 4 with nothing to republish
                const LadderTickTopOut sc = LadderTickTop(ctl, m, false, seen, seen, 0, true, {}, false, 2, 250.0);
                const LadderTickTopOut sk = LadderTickTop(ctl, m, false, seen, seen, 0, false, {}, false, 2, 250.0);
                check(sc.mem.ask == 0 && !sc.mem.pending && sc.nc.costAsk == 0 && !sc.nc.costPending && sc.publish && sk.nc.costAsk == 4 && sk.nc.costPending && !sk.publish,
                      L"ladder (P733 switch 5): a source change clears the cost memory (ask 0, republished); arm: no change keeps ask 4",
                      std::format(L"mem {} {} ask {} pending {} publish {} | arm ask {} pending {} publish {}", sc.mem.ask, sc.mem.pending, sc.nc.costAsk, sc.nc.costPending, sc.publish, sk.nc.costAsk, sk.nc.costPending, sk.publish));
                // (6) stuck swap (orchestrator 14:22): past the 3.5 s hold the window is judged, no cost code is delivered while the swap is open,
                // the down step takes a frame-rate rung; arm: the swap closed -> the cost rung is asked first. Pinned: a cost ask already
                // pending holds every ordinary step until it lands or kCostSwapMaxMs (the backstop still steps); P738: a severe window
                // past the hold releases it (row below)
                const LadderWinPath pj = LadderWindowPath(true, 0, false, true, 3600.0), ph = LadderWindowPath(true, 0, false, true, 1000.0);
                const LadderCtl c0;
                const LadderCtl dOpen = LadderCtlDown(c0, LadderAvailLive(c0, false, 0, 8, 8, LadderCostDeliverCode(kLadderCostLive, 3, true)), false);
                const LadderCtl dShut = LadderCtlDown(c0, LadderAvailLive(c0, false, 0, 8, 8, LadderCostDeliverCode(kLadderCostLive, 3, false)), false);
                const LadderCtl dHeld = LadderCtlDown(ctl, LadderAvailLive(ctl, false, 0, 8, 8, 0), false), dBack = LadderCtlDown(ctl, LadderAvailLive(ctl, false, 0, 8, 8, 0), true);
                check(pj == LadderWinPath::Judge && ph == LadderWinPath::SwapHold && !dOpen.costPending && !(dOpen.pos == c0.pos)
                      && dShut.costPending && dShut.costAsk == 3 && dShut.pos == c0.pos && dHeld.pos == ctl.pos && dHeld.costPending && !(dBack.pos == ctl.pos),
                      L"ladder (P733 stuck swap): past the 3.5 s hold the window is judged; no cost code while the swap is open -> a frame-rate rung; arm: swap closed -> cost ask 3 first; a pending ask holds (backstop steps)",
                      std::format(L"path {} / {} | open: pending {} level {} | shut: pending {} ask {} level {} | held level {} pending {} | backstop level {}", int(pj), int(ph), dOpen.costPending, dOpen.pos.level,
                                  dShut.costPending, dShut.costAsk, dShut.pos.level, dHeld.pos.level, dHeld.costPending, dBack.pos.level));
                // (7) P738 (orchestrator 14:31): the pending ask's swap past the 3.5 s hold: a SEVERE window releases the hold, the down step
                // takes the next rung (no fast model -> 2X), the ask stays pending (ask kept, no fresh-ask branch); arms: ordinary window,
                // under the cap, no swap open, no ask pending -> no release; unknown age -> released; a pending half still holds
                const bool rel = LadderCostHoldReleased(ctl.costPending, true, 3600.0, true);
                const bool aOrd = LadderCostHoldReleased(ctl.costPending, true, 3600.0, false), aCap = LadderCostHoldReleased(ctl.costPending, true, 3000.0, true);
                const bool aShut = LadderCostHoldReleased(ctl.costPending, false, -1.0, true), aNone = LadderCostHoldReleased(false, true, 3600.0, true);
                const bool aAge = LadderCostHoldReleased(ctl.costPending, true, -1.0, true);
                const RungAvail av = LadderAvailLive(ctl, false, 0, 8, 8, LadderCostDeliverCode(kLadderCostLive, 3, true));
                const LadderCtl dRel = LadderCtlDown(ctl, av, false, rel), dOrd = LadderCtlDown(ctl, av, false, aOrd);
                LadderCtl hp = ctl; hp.pending = true;
                const bool halfHolds = LadderStepHeld(hp, false, true) && LadderCtlDown(hp, av, false, true).pos == hp.pos;
                check(ctl.costPending && rel && !LadderStepHeld(ctl, false, rel) && !(dRel.pos == ctl.pos) && dRel.costPending && dRel.costAsk == ctl.costAsk
                      && !LadderCostAskedNow(ctl, dRel) && LadderCostAskedNow(c0, dShut)
                      && !aOrd && LadderStepHeld(ctl, false, aOrd) && dOrd.pos == ctl.pos && !aCap && !aShut && !aNone && aAge && halfHolds,
                      L"ladder (P738 stuck cost swap): past the 3.5 s hold a severe window releases the pending ask's hold -> the next rung, ask kept pending; arms: ordinary / under cap / no swap / no ask -> held; unknown age -> released; a pending half holds",
                      std::format(L"rel {} level {} -> {} pending {} ask {} | ord {} cap {} shut {} none {} age {} half {}", rel, ctl.pos.level, dRel.pos.level, dRel.costPending, dRel.costAsk,
                                  aOrd, aCap, aShut, aNone, aAge, halfHolds));
                // (8) P742 (orchestrator 14:40): no open span is unbounded: the handover..retire exclusion ends kOverlapLeftOutCapMs (3.5 s)
                // after the handover (P302), the swap (open at least as long) is past its hold, so a severe window there reaches the judged
                // path and P738's release takes the next rung (ask kept pending); arms: 3499 ms after the handover -> still left out;
                // an ordinary window past the cap -> no release, pos unchanged
                const bool ovOut = AdmissionOverlapLeftOut(true, true, 3600.0) == nullptr, ovArm = AdmissionOverlapLeftOut(true, true, 3499.0) != nullptr;
                const bool ovJudge = LadderWindowPath(true, 0, false, true, 5000.0) == LadderWinPath::Judge;
                const bool ovRel = LadderCostHoldReleased(ctl.costPending, true, 5000.0, true), ovOrd = LadderCostHoldReleased(ctl.costPending, true, 5000.0, false);
                const LadderCtl dOv = LadderCtlDown(ctl, av, false, ovRel), dOvOrd = LadderCtlDown(ctl, av, false, ovOrd);
                check(ovOut && ovArm && ovJudge && ovRel && !(dOv.pos == ctl.pos) && dOv.costPending && dOv.costAsk == ctl.costAsk && !ovOrd && dOvOrd.pos == ctl.pos,
                      L"ladder (P742 overlap bound): 3.5 s after the handover the window is judged, the swap is past its hold, a severe window releases the pending ask's hold -> the next rung; arms: 3499 ms -> left out; ordinary window -> held",
                      std::format(L"out {} arm {} judge {} rel {} level {} -> {} pending {} ask {} | ord {} level {}", ovOut, ovArm, ovJudge, ovRel, ctl.pos.level, dOv.pos.level,
                                  dOv.costPending, dOv.costAsk, ovOrd, dOvOrd.pos.level));
            }
            {   // P726 (orchestrator 12-06): while any swap is open the ladder takes no step (window not counted); only the backstop steps
                using P = LadderWinPath;
                bool holds = true;
                for (int lv = 0; lv <= 2; ++lv) for (int so = 0; so <= 1; ++so) holds &= LadderWindowPath(so != 0, lv, false, true, 1000.0) == P::SwapHold;
                const bool noScreen = LadderWindowPath(false, 0, true, true, 1000.0) == P::SwapHold;      // no screen gate -> no backstop inside a swap
                const bool lv2 = LadderWindowPath(true, 2, true, true, 1000.0) == P::SwapHold;            // level 2: no backstop step
                const bool back = LadderWindowPath(true, 1, true, true, 1000.0) == P::Backstop;           // the backstop first, even inside a swap
                const bool closed = LadderWindowPath(true, 0, false, false, -1.0) == P::Judge;            // after the landing: judged again
                // arms: the P721 order (no swap hold) judges the swap window; the reversed order (hold first) would hold the catastrophic window
                const bool armP721 = LadderWindowPath(true, 0, false, false, 1000.0) != P::SwapHold;
                const auto rev = [](bool s, int l, bool c, bool o) { return o ? P::SwapHold : LadderWindowPath(s, l, c, o, 1000.0); };
                const bool armOrder = rev(true, 1, true, true) != LadderWindowPath(true, 1, true, true, 1000.0);
                check(holds && noScreen && lv2 && back && closed && armP721 && armOrder,
                      L"ladder (P726): swap open -> no step, window not counted (all levels, screen on/off); swap + catastrophic + screen + level < 2 -> backstop; closed -> judged (arms: no hold -> judged; hold first -> backstop lost)",
                      std::format(L"holds {} noScreen {} lv2 {} back {} closed {} armP721 {}", holds, noScreen, lv2, back, closed, armP721));
            }
            {   // P729 (orchestrator 12-06 14:15, decision 1): the swap hold is capped at 3.5 s per open swap (the P289 excuse limit)
                using P = LadderWinPath;
                static_assert(kSwapHoldMaxMs == kSwapExcuseBeforeHandoverMs, "P729: the swap hold cap is the P289 excuse limit");
                const bool in0 = LadderWindowPath(true, 0, false, true, 0.0) == P::SwapHold;
                const bool in1 = LadderWindowPath(false, 1, false, true, 3499.0) == P::SwapHold;
                const bool at = LadderWindowPath(true, 0, false, true, 3500.0) == P::Judge;           // the cap: the P289 / P302 rules again
                const bool late = LadderWindowPath(false, 0, true, true, 10000.0) == P::Judge;        // no screen gate: bounded too
                const bool unknown = LadderWindowPath(true, 0, false, true, -1.0) == P::Judge;        // open, no known age: no hold
                const bool back = LadderWindowPath(true, 0, true, true, 100.0) == P::Backstop;        // the backstop still first
                // arm: the P726 helper (no cap: open -> hold) holds at 3500 ms (outcome flips)
                const auto p726 = [](bool s, int l, bool c, bool o) { return (s && l < 2 && c) ? P::Backstop : o ? P::SwapHold : P::Judge; };
                const bool arm = p726(true, 0, false, true) != LadderWindowPath(true, 0, false, true, 3500.0);
                check(in0 && in1 && at && late && unknown && back && arm,
                      L"ladder (P729): the swap hold lasts < 3.5 s per open swap; at 3.5 s (any screen state), or with no known age, the window is judged again; backstop first (arm: uncapped hold flips)",
                      std::format(L"in0 {} in1 {} at {} late {} unknown {} back {} arm {}", in0, in1, at, late, unknown, back, arm));
            }
            {   // P729 (decision 2): the quick start counts as a swap, capped the same way (its age from the traced start = the quick handover)
                using P = LadderWinPath;
                const double qIn = LadderSwapOpenAgeMs(true, 1000.0, false, -1.0), qOut = LadderSwapOpenAgeMs(true, 3600.0, false, -1.0);
                const bool held = LadderWindowPath(true, 0, false, true, qIn) == P::SwapHold;
                const bool capped = LadderWindowPath(true, 0, false, true, qOut) == P::Judge;
                const bool both = LadderSwapOpenAgeMs(true, 3600.0, true, 200.0) == 3600.0 && LadderSwapOpenAgeMs(true, 200.0, true, 3600.0) == 3600.0;
                const bool none = LadderSwapOpenAgeMs(false, 5000.0, false, 5000.0) < 0.0;
                const bool coreOnly = LadderSwapOpenAgeMs(false, -1.0, true, 800.0) == 800.0;
                // arm: the age from the core's m_swap only (quick start: no m_swap) is unknown -> the quick start would not be held (flips)
                const bool arm = LadderWindowPath(true, 0, false, true, LadderSwapOpenAgeMs(false, 1000.0, false, -1.0)) != LadderWindowPath(true, 0, false, true, qIn);
                check(held && capped && both && none && coreOnly && arm,
                      L"ladder (P729): the quick start is held like a swap (age from its traced start), capped at 3.5 s; the age is the larger of the traced and core spans (arm: core-only age flips)",
                      std::format(L"held {} capped {} both {} none {} coreOnly {} arm {}", held, capped, both, none, coreOnly, arm));
            }
            {   // P683 (B2b-1): the cost memory survives a new graph (the landing swap), the ask epoch is set only on a fresh ask, a source change clears it
                LadderCtl asked = LadderCtlDown({}, { false, 4, 3 }, false); asked.costPendingMs = 750.0;
                const LadderCostMem m = LadderCostMemOf(asked, {}, 7);
                const LadderCtl wiped = LadderCtlNewGraph(), back = LadderCtlReseed(wiped, m);
                check(m.pending && m.ask == 3 && m.askEpoch == 7 && back.costPending && back.costAsk == 3 && back.costPendingMs == 750.0 && back.pos == LadderPos{} && back.cap == 0
                      && !wiped.costPending && wiped.costAsk == 0,
                      L"ladder cost rung (P683 persistence): a pending ask 3 (750 ms) survives the new graph through the memory (arm: no re-seed -> cleared)",
                      std::format(L"mem {} {} ep {}; re-seeded {} {} {} ms; wiped {} {}", m.pending, m.ask, m.askEpoch, back.costPending, back.costAsk, back.costPendingMs, wiped.costPending, wiped.costAsk));
                const LadderCostMem still = LadderCostMemOf(asked, m, 8), fresh = LadderCostMemOf(asked, {}, 8);
                LadderCtl landed = asked; landed.costPending = false; landed.costTaken = 3;
                const LadderCostMem lm = LadderCostMemOf(landed, m, 9);
                const LadderCtl lre = LadderCtlReseed({}, lm);
                check(still.askEpoch == 7 && fresh.askEpoch == 8 && !lm.pending && lm.taken == 3 && lm.ask == 3 && lre.costTaken == 3 && lre.costAsk == 3 && !lre.costPending,
                      L"ladder cost rung (P683 ask epoch): kept while the ask stays pending, set on a fresh ask (arm: fresh at 8 -> 8); a landed cap (ask 3, taken 3) re-seeds too",
                      std::format(L"pending ep {} fresh ep {}; landed taken {} ask {} pending {}; re-seeded taken {} ask {}", still.askEpoch, fresh.askEpoch, lm.taken, lm.ask, lm.pending, lre.costTaken, lre.costAsk));
                const LadderCostMem kept = LadderCostMemFor(m, false), cleared = LadderCostMemFor(m, true);
                const LadderCtl cre = LadderCtlReseed(LadderCtlNewGraph(), cleared), kre = LadderCtlReseed(LadderCtlNewGraph(), kept);
                LadderCtl dead; dead.costDead = true;
                const LadderCtl dcl = LadderCtlReseed(dead, LadderCostMemFor(LadderCostMemOf(dead, {}, 3), true));
                check(!cre.costPending && cre.costAsk == 0 && kre.costPending && kre.costAsk == 3 && !dcl.costDead,
                      L"ladder cost rung (P683 source change): the clear empties the memory and the re-seed zeroes the cost fields, dead included (arm: no source change -> the ask kept)",
                      std::format(L"cleared {} {}; kept {} {}; dead after clear {}", cre.costPending, cre.costAsk, kre.costPending, kre.costAsk, dcl.costDead));
            }
            {   // P690 (B2b-2a): Auto's view under the ask -> the delivery tick's signals (ask 3 asked on epoch 7)
                const LadderCtl ask = LadderCtlDown({}, { false, 4, 3 }, false);
                const LadderCostMem m = LadderCostMemOf(ask, {}, 7);
                const LadderCostSeen rt = LadderCostSeenUnpack(LadderCostSeenPack({ 0x89ABCDEFu, 5, true }));
                const LadderCostSig z = LadderCostSigFrom(m, 7, LadderCostSeenUnpack(0), false), za = LadderCostSigFrom(m, 7, { 7, 3, true }, false);
                const LadderCostSig nop = LadderCostSigFrom(LadderCostMemOf(LadderCtl{}, {}, 7), 7, { 7, 3, true }, false);
                check(rt.epoch == 0x89ABCDEFu && rt.code == 5 && rt.same && !z.landed && !z.sameGraph && !z.swapOpened && za.sameGraph && !nop.sameGraph && !nop.swapOpened,
                      L"ladder cost rung (P690 seen word): round-trip; the zero word is inert (arm: seen same under code 3 on the ask's epoch -> same graph); no pending ask -> no signal",
                      std::format(L"rt {:X} {} {}; zero {} {} {}; arm {}; no ask {} {}", rt.epoch, rt.code, rt.same, z.landed, z.sameGraph, z.swapOpened, za.sameGraph, nop.sameGraph, nop.swapOpened));
                const LadderCostSig ls = LadderCostSigFrom(m, 9, { 9, 3, true }, false), le = LadderCostSigFrom(m, 7, { 7, 3, true }, false),
                                    lc = LadderCostSigFrom(m, 9, { 9, 2, true }, false);
                const LadderCtl l = LadderCtlTick(ask, 8, 250.0, ls);
                check(ls.landed && !le.landed && !lc.landed && !l.costPending && l.costTaken == 3 && l.costAsk == 3 && !l.costDead,
                      L"ladder cost rung (P690 asked -> landed): Auto same under code 3 on a later graph -> landed, taken 3 (arms: the ask's own graph -> not landed; code 2 -> not landed)",
                      std::format(L"landed {} own {} code2 {}; tick pending {} taken {} ask {} dead {}", ls.landed, le.landed, lc.landed, l.costPending, l.costTaken, l.costAsk, l.costDead));
                const LadderCostSig so = LadderCostSigFrom(m, 7, { 7, 3, true }, true);
                const LadderCtl g = LadderCtlTick(ask, 8, 250.0, le), w = LadderCtlTick(ask, 8, 250.0, so);
                check(le.sameGraph && !g.costPending && g.costDead && g.costAsk == 0 && !so.sameGraph && so.swapOpened && w.costPending && !w.costDead,
                      L"ladder cost rung (P690 asked -> same graph -> gave up): Auto same under code 3 on the ask's graph, no swap -> dead, ask back to 0 (arm: a swap open -> waits)",
                      std::format(L"same {} -> pending {} dead {} ask {}; swap open same {} opened {} -> pending {} dead {}", le.sameGraph, g.costPending, g.costDead, g.costAsk, so.sameGraph, so.swapOpened, w.costPending, w.costDead));
                const LadderCostSig ap = LadderCostSigFrom(m, 7, { 7, 3, false, true }, false), none = LadderCostSigFrom(m, 7, {}, false);   // P694: the applied bit
                LadderCtl a = ask, n = ask;
                for (int i = 0; i < 40; ++i) { a = LadderCtlTick(a, 8, 250.0, ap); n = LadderCtlTick(n, 8, 250.0, none); }
                check(ap.swapOpened && !ap.sameGraph && a.costPending && !a.costDead && !n.costPending && n.costDead,
                      L"ladder cost rung (P690 asked -> applied, rebuild outstanding): still pending at 10 s (the 30 s timer) (arm: nothing seen -> gave up at 10 s)",
                      std::format(L"opened {}; applied pending {} dead {}; none pending {} dead {}", ap.swapOpened, a.costPending, a.costDead, n.costPending, n.costDead));
                const bool sn = LadderCostSameNow(true, false, 7, 6), sa = LadderCostSameNow(true, false, 7, 7), ss = LadderCostSameNow(true, true, 7, 6),
                           sf = LadderCostSameNow(false, false, 7, -1);
                check(sn && !sa && !ss && !sf,
                      L"ladder cost rung (P690 same latch): no 'same' on the epoch Auto applied on (an in-place / live apply clears the settings flag before the epoch moves) (arm: applied on 6 -> same on 7); none while a swap is open",
                      std::format(L"other {} applied {} swap {} differs {}", sn, sa, ss, sf));
                const bool r = LadderAskRaised(3, 0), r2 = LadderAskRaised(4, 3), dn = LadderAskRaised(0, 3), eq = LadderAskRaised(3, 3);
                check(r && r2 && !dn && !eq,
                      L"ladder cost rung (P690 ask input): a raised ask is an Auto input (0 -> 3, 3 -> 4) (arms: 3 -> 0, the new graph's gap or a give-up, is none; unchanged is none)",
                      std::format(L"0->3 {} 3->4 {} 3->0 {} 3->3 {}", r, r2, dn, eq));
                // P694 (pre-flip hole 1): the applied bit round-trips; swapOpened keys on it, not on "not same"
                const LadderCostSeen ra = LadderCostSeenUnpack(LadderCostSeenPack({ 7, 3, false, true })), rn = LadderCostSeenUnpack(LadderCostSeenPack({ 7, 3, true, false }));
                const LadderCostSig lat = LadderCostSigFrom(m, 7, { 7, 3, false, false }, false), apb = LadderCostSigFrom(m, 7, { 7, 3, false, true }, false);
                LadderCtl lt = ask, at = ask;
                for (int i = 0; i < 40; ++i) { lt = LadderCtlTick(lt, 8, 250.0, lat); at = LadderCtlTick(at, 8, 250.0, apb); }
                const bool an = LadderCostAppliedNow(7, 3, 7, 3), ao = LadderCostAppliedNow(7, 3, 6, 3), ac = LadderCostAppliedNow(7, 3, 7, 0), a0 = LadderCostAppliedNow(7, 0, 7, 0);
                check(ra.applied && !ra.same && ra.code == 3 && !rn.applied && rn.same && !lat.swapOpened && !lat.sameGraph && !lt.costPending && lt.costDead &&
                      apb.swapOpened && at.costPending && !at.costDead && an && !ao && !ac && !a0,
                      L"ladder cost rung (P694 applied bit): the latched epoch with no apply under the ask (same blocked) is NOT swap opened -> gives up at 10 s (arm: the applied bit -> swap opened, pending past 10 s); applied only for this ask on this epoch",
                      std::format(L"rt applied {} {} code {}; latch opened {} same {} -> pending {} dead {}; applied opened {} -> pending {} dead {}; now {} other epoch {} no ask {} code 0 {}",
                                  ra.applied, rn.applied, ra.code, lat.swapOpened, lat.sameGraph, lt.costPending, lt.costDead, apb.swapOpened, at.costPending, at.costDead, an, ao, ac, a0));
                // P694 (hole 3): a fresh ask zeroes the seen word (a stale seen from an earlier ask / source cannot answer it)
                const bool fr = LadderCostFreshAsk(ask, {}), kp = LadderCostFreshAsk(ask, m), na = LadderCostFreshAsk(LadderCtl{}, {});
                const LadderCostSig stale = LadderCostSigFrom(m, 9, { 9, 3, true }, false), zeroed = LadderCostSigFrom(m, 9, LadderCostSeenUnpack(0), false);
                check(fr && !kp && !na && stale.landed && !zeroed.landed,
                      L"ladder cost rung (P694 fresh ask): a fresh ask zeroes the seen word, the zero gives no landing (arm: a kept stale seen would land); a kept pending ask or no ask is not fresh",
                      std::format(L"fresh {} kept {} none {}; stale landed {} zeroed landed {}", fr, kp, na, stale.landed, zeroed.landed));
                // P694 (hole 2): a live apply with no multiplier change under the pending cost ask is a new graph (the epoch moves)
                // P699: ... the epoch only (orchestrator 12-06), not a new graph
                const LiveApplyReset lva = LadderLiveApplyReset(false, false, true), lvn = LadderLiveApplyReset(false, false, false), lvm = LadderLiveApplyReset(true, false, true);
                check(lva.epochOnly && !lva.newGraph && !lva.clearHist && !lva.routeHold && !lvn.epochOnly && !lvn.newGraph && !lvn.clearHist && lvm.newGraph && !lvm.epochOnly && lvm.clearHist && lvm.routeHold,
                      L"ladder cost rung (P694/P699 live landing): a live apply with no multiplier change under the pending cost ask moves the epoch only (arm: no ask -> none; a multiplier change is a new graph as before)",
                      std::format(L"ask only {} new {} {} {}; none {} {} {}; mult {} {} {} {}", lva.epochOnly, lva.newGraph, lva.clearHist, lva.routeHold, lvn.epochOnly, lvn.newGraph, lvn.clearHist, lvm.newGraph, lvm.epochOnly, lvm.clearHist, lvm.routeHold));
                // P699 (orchestrator 12-06): the live landing's epoch-only bump keeps rung 2 and the half-dead flag (the FG graph keeps its fast
                // model), keeps the cost ask in the word (no gap) and still lands the ask; arm: a real new graph resets (half-dead gone, rung 2 off)
                {
                    LadderWord lw0{ 7, { 1, true, false }, 0, 3, true };
                    std::atomic<uint64_t> we{ LadderPack(lw0) }, wg{ LadderPack(lw0) }, w2{ LadderPack(lw0) }; std::atomic<uint32_t> mk{ 0 }, mk2{ 0 };
                    const uint64_t seen0 = we.load();
                    LadderWordEpochOnly(we, mk); LadderWordNewGraph(wg, -1); LadderWordEpochOnly(w2, mk2); LadderWordEpochOnly(w2, mk2);
                    const LadderWord ue = LadderUnpack(we.load()), ug = LadderUnpack(wg.load());
                    LadderCtl ce = ask; ce.halfDead = true; ce.pos = ue.pos; LadderCtl cg = ce;
                    const bool re = LadderTickTopReset(false, seen0, we.load(), mk.load()), rg = LadderTickTopReset(false, seen0, wg.load(), mk.load()),
                               r2 = LadderTickTopReset(false, seen0, w2.load(), mk2.load()), rm = LadderTickTopReset(false, seen0, we.load(), mk.load() + 1),
                               rr = LadderTickTopReset(true, seen0, we.load(), mk.load()), rs0 = LadderTickTopReset(false, seen0, seen0, 0);
                    if (re) ce = LadderCtlNewGraph(); ce.pos = ue.pos;
                    if (rg) cg = LadderCtlNewGraph(); cg.pos = ug.pos;
                    const LadderCostSig sl = LadderCostSigFrom(m, ue.epoch, { ue.epoch, 3, true }, false);
                    const LadderCtl cl = LadderCtlTick(ce, 8, 250.0, sl);
                    check(ue.epoch == 8 && mk.load() == 8 && ue.pos.rung2On && ue.pos.level == 1 && ue.costAsk == 3 && ue.costPending && !re && ce.halfDead && ce.costPending &&
                          sl.landed && !cl.costPending && cl.costTaken == 3 && cl.halfDead && rg && !cg.halfDead && !ug.pos.rung2On && ug.costAsk == 0 && r2 && rm && rr && !rs0,
                          L"ladder cost rung (P699 live landing = epoch only): rung 2, the half-dead flag and the cost ask stay, the ask lands on the new epoch (arm: a real new graph resets: half-dead gone, rung 2 off, ask cleared; two bumps / a wrong marker / a raised reset reset too)",
                          std::format(L"epoch {} mark {} r2 {} lvl {} ask {} {}; reset {} halfDead {} pending {}; landed {} -> pending {} taken {} halfDead {}; new graph reset {} halfDead {} r2 {} ask {}; two {} mark {} raised {} none {}",
                                      ue.epoch, mk.load(), ue.pos.rung2On, ue.pos.level, ue.costAsk, ue.costPending, re, ce.halfDead, ce.costPending, sl.landed, cl.costPending, cl.costTaken, cl.halfDead,
                                      rg, cg.halfDead, ug.pos.rung2On, ug.costAsk, r2, rm, rr, rs0));
                }
                // P707 (orchestrator 12-06): the epoch-only bump only with the FG method, quality and multiplier unchanged; arm: an FG
                // quality change under the ask is a new graph (reset), not epoch-only
                {
                    struct FgS { unsigned fgBackend = 0, vfgQuality = 1, fgTier = 1, multiplier = 4; int fgLite = 0; };
                    FgS a, q = a, t = a, b = a, l = a, mm = a; q.vfgQuality = 2; t.fgTier = 0; b.fgBackend = 2; l.fgLite = 1; mm.multiplier = 2;
                    const bool sa = LadderFgSame(a, a), sq = LadderFgSame(a, q), st = LadderFgSame(a, t), sb = LadderFgSame(a, b), sl2 = LadderFgSame(a, l), sm = LadderFgSame(a, mm);
                    const LiveApplyReset same = LadderLiveApplyReset(false, false, true, sa), qch = LadderLiveApplyReset(false, false, true, sq), noAsk = LadderLiveApplyReset(false, false, false, sq);
                    check(sa && !sq && !st && !sb && !sl2 && !sm && same.epochOnly && !same.newGraph && qch.newGraph && !qch.epochOnly && !qch.clearHist && !noAsk.newGraph && !noAsk.epochOnly,
                          L"ladder cost rung (P707 live landing): epoch only when FG method / quality / multiplier stay; an FG quality change under the ask is a new graph (arm: quality changed -> not epoch-only); no ask -> none",
                          std::format(L"same {} q {} t {} b {} lite {} mult {}; same -> epoch {} new {}; quality -> new {} epoch {} hist {}; no ask -> new {} epoch {}",
                                      sa, sq, st, sb, sl2, sm, same.epochOnly, same.newGraph, qch.newGraph, qch.epochOnly, qch.clearHist, noAsk.newGraph, noAsk.epochOnly));
                }
                // P707 (B2b-2a part 2): the multiplier hold (latched at the pending ask, Decide's copy only)
                {
                    LadderMultHold h0; const LadderMultHold h1 = LadderMultHoldTick(h0, 3, true, 4, 1000.0);   // ask 3 pending at 4x -> latched 4
                    const int c40 = LadderMultHoldCap(0, h1), c42 = LadderMultHoldCap(2, h1), cNo = LadderMultHoldCap(0, h0), c48 = LadderMultHoldCap(8, h1);
                    // the new-graph gap: ask 0 at +1 s and +2 s (two Auto ticks) while 2x runs; the re-seeded ask 3 at +2.2 s is not fresh
                    LadderMultHold g = LadderMultHoldTick(h1, 0, false, 2, 2000.0); g = LadderMultHoldTick(g, 0, false, 2, 3000.0);
                    const int gapCap = LadderMultHoldCap(0, g); g = LadderMultHoldTick(g, 3, true, 2, 3200.0);
                    LadderMultHold ga = h1; ga.askSeen = 0; ga = LadderMultHoldTick(ga, 3, true, 2, 3200.0);   // arm: the gap forgot the ask -> re-latches 2
                    const LadderMultHold gc = LadderMultHoldTick(h1, 0, false, 2, 3600.0);                    // 2.6 s with no ask -> cleared
                    // a raised ask's give-up 4 -> 3 (not pending) keeps the latch; a later raised pending ask re-latches the running multiplier
                    LadderMultHold r = LadderMultHoldTick(h0, 4, true, 4, 0.0); r = LadderMultHoldTick(r, 3, false, 2, 500.0);
                    const LadderMultHold rr2 = LadderMultHoldTick(r, 4, true, 2, 900.0);
                    // a new source clears at once (arm: no clear -> still 4 within the time bound); no latch below 2x
                    const LadderMultHold sc = LadderMultHoldTick(h1, 0, false, 2, 1100.0, true), sn = LadderMultHoldTick(h1, 0, false, 2, 1100.0), lo = LadderMultHoldTick(h0, 3, true, 1, 0.0);
                    check(h1.latched == 4 && c40 == 4 && c42 == 2 && cNo == 0 && c48 == 4 && gapCap == 4 && g.latched == 4 && ga.latched == 2 && gc.latched == 0 && LadderMultHoldCap(0, gc) == 0 &&
                          r.latched == 4 && rr2.latched == 2 && sc.latched == 0 && sn.latched == 4 && lo.latched == 0,
                          L"ladder cost rung (P707 multiplier hold): resolved 0 / running 2 / latched 4 -> 4 (arms: no ask -> resolved; resolved 2 -> 2); the gap across two Auto ticks holds 4 (arm: the gap forgetting the ask re-latches 2); "
                          L"2.5 s with no ask clears; a give-up 4 -> 3 keeps, a later raise re-latches; a new source clears at once (arm: no clear keeps); no latch below 2x",
                          std::format(L"latched {} caps {} {} {} {}; gap {} {} arm {} cleared {}; give-up {} raise {}; source {} arm {} low {}",
                                      h1.latched, c40, c42, cNo, c48, gapCap, g.latched, ga.latched, gc.latched, r.latched, rr2.latched, sc.latched, sn.latched, lo.latched));
                }
                // P707 (orchestrator 12-06): the landing clears the window history: one stale bad window + one fresh bad window step down
                // without the clear; with it the fresh one alone does not (arm: no landing keeps the stale window -> steps down)
                {
                    AdmWin hist[4] = { { 20, 20 }, { 0, 0 }, { 0, 0 }, { 0, 0 } }; int n = 1;   // one bad window before the landing
                    auto push = [](AdmWin* h, int& hn) { for (int i = 3; i > 0; --i) h[i] = h[i - 1]; h[0] = { 20, 20 }; hn = std::min(hn + 1, 4); };
                    AdmWin hk[4]; std::copy(hist, hist + 4, hk); int nk = n;
                    const LadderAdmReset al = LadderCostLandAdm(true, n, 5, 0), ak = LadderCostLandAdm(false, nk, 5, 0);
                    n = al.histN; nk = ak.histN; push(hist, n); push(hk, nk);
                    const bool downL = AdmissionBad(hist, n, 1, false), downK = AdmissionBad(hk, nk, 1, false);
                    check(!downL && downK && al.histN == 0 && al.good == 0 && al.grace == 2 && ak.histN == 1 && ak.good == 5 && ak.grace == 0 && LadderCostLandAdm(true, 3, 1, 8).grace == 8,
                          L"ladder cost rung (P707 landing): the landing clears the window history and good count (grace 2): a fresh bad window alone does not step down (arm: no clear -> the stale one + the fresh one step down)",
                          std::format(L"landed: down {} hist {} good {} grace {}; kept: down {} hist {} good {} grace {}", downL, al.histN, al.good, al.grace, downK, ak.histN, ak.good, ak.grace));
                }
                // P713 (a): a source clear while the word still carries the old ask 4 (pending) latches nothing until Auto reads ask 0
                // (arm: suppress forced off after the clear -> re-latches 2); clear + ask 0 in one tick is not suppressed (a later fresh ask latches)
                {
                    LadderMultHold h0; const LadderMultHold h1 = LadderMultHoldTick(h0, 4, true, 4, 0.0);
                    LadderMultHold s = LadderMultHoldTick(h1, 4, true, 2, 1000.0, true); const LadderMultHold s2 = LadderMultHoldTick(s, 4, true, 2, 2000.0);
                    LadderMultHold sa = s; sa.suppress = false; sa = LadderMultHoldTick(sa, 4, true, 2, 2000.0);
                    LadderMultHold sz = LadderMultHoldTick(s2, 0, false, 2, 3000.0); sz = LadderMultHoldTick(sz, 3, true, 2, 4000.0);
                    LadderMultHold c0 = LadderMultHoldTick(h0, 0, false, 2, 0.0, true); const bool c0s = c0.suppress; c0 = LadderMultHoldTick(c0, 2, true, 3, 1000.0);
                    check(s.latched == 0 && s2.latched == 0 && s2.askSeen == 0 && sa.latched == 2 && sz.latched == 2 && !sz.suppress && !c0s && c0.latched == 3,
                          L"ladder cost rung (P713 hold source race): after a source clear the old ask on the word latches nothing until ask 0 is read (arm: no suppression -> re-latches 2); clear + ask 0 together is not suppressed",
                          std::format(L"clear {} next {} seen {} arm {}; after 0 {} sup {}; clear+0 sup {} then {}", s.latched, s2.latched, s2.askSeen, sa.latched, sz.latched, sz.suppress, c0s, c0.latched));
                }
                // P713 (b): the 2.5 s clear clock runs only while Active: latched 4, 10 s not Active with ask 0, then Active ask 4 not
                // pending -> still 4 (arm: the same 10 s Active clears and the re-seeded landed ask does not re-latch -> 0)
                {
                    LadderMultHold h0; const LadderMultHold h1 = LadderMultHoldTick(h0, 4, true, 4, 0.0);
                    LadderMultHold i = h1; LadderMultHold a = h1;
                    for (int t = 1; t <= 10; ++t) { i = LadderMultHoldTick(i, 0, false, 2, t * 1000.0, false, false); a = LadderMultHoldTick(a, 0, false, 2, t * 1000.0); }
                    i = LadderMultHoldTick(i, 4, false, 2, 11000.0); a = LadderMultHoldTick(a, 4, false, 2, 11000.0);
                    const LadderMultHold ip = LadderMultHoldTick(h0, 4, true, 4, 0.0, false, false);   // not Active: nothing latches
                    check(i.latched == 4 && a.latched == 0 && ip.latched == 0,
                          L"ladder cost rung (P713 hold Active guard): time outside Active does not count toward the clear (arm: Active the whole time -> cleared, no re-latch); nothing latches while not Active",
                          std::format(L"inactive {} active arm {} latch-inactive {}", i.latched, a.latched, ip.latched));
                }
                // P713 (c): the landing resets the screen gate: 8 missing pre-landing windows are Catastrophic; after the landing reset not (arm: no landing)
                {
                    ScreenGate gl, gk; ScrWin bad{}; bad.expected = 100; bad.drawn = 0; bad.qpOk = true;
                    for (int k = 0; k < kScrWins; ++k) { gl.Push(bad); gk.Push(bad); }
                    const bool before = gl.Catastrophic();
                    if (LadderCostLandAdm(true, 4, 1, 0).scrReset) gl.Reset();
                    if (LadderCostLandAdm(false, 4, 1, 0).scrReset) gk.Reset();
                    check(before && !gl.Catastrophic() && gk.Catastrophic(),
                          L"ladder cost rung (P713 landing): the landing resets the screen gate (no catastrophic step from pre-landing windows; arm: no landing -> still catastrophic)",
                          std::format(L"before {} landed {} kept {}", before, gl.Catastrophic(), gk.Catastrophic()));
                }
                // P713 (d): the R-RATE1 restore is off under a cost ask or a latched hold (P718: the store is live again and gated the same way)
                check(LadderRateRestoreOk(0, 0) && !LadderRateRestoreOk(4, 0) && !LadderRateRestoreOk(0, 4) && LadderRateRestoreOk(0, 1),
                      L"ladder cost rung (P713 R-RATE1 gate): no rate-graph restore while the word carries a cost ask or the hold is latched (arm: no ask, no hold -> restore ok)",
                      std::format(L"{} {} {} {}", LadderRateRestoreOk(0, 0), LadderRateRestoreOk(4, 0), LadderRateRestoreOk(0, 4), LadderRateRestoreOk(0, 1)));
                // P718 R1: the same-graph tick always leaves (never reaches the change path), over all 64 combinations of its six inputs;
                // arm: the store is true in exactly one of them (so a tick whose exit were the store's condition, the P667 shape, fails)
                {
                    int leaves = 0, stores = 0;
                    for (int m = 0; m < 64; ++m) {
                        const LadderSameGraphOut o = LadderSameGraphTick((m & 1) != 0, (m & 2) == 0, (m & 4) != 0, (m & 8) ? 2 : 0, (m & 16) ? 4 : 0, (m & 32) ? 4 : 0);
                        leaves += o.leave ? 1 : 0; stores += o.store ? 1 : 0;
                    }
                    check(leaves == 64 && stores == 1,
                          L"ladder cost rung (P718 same graph): the same-graph tick always ends there, store or not (arm: the store holds in exactly 1 of 64 cases)",
                          std::format(L"leaves {} stores {}", leaves, stores));
                }
                // P718 R2: no store of a graph planned under a cost ask or a latched hold (arm: no ask, no hold -> stored)
                {
                    const bool a = LadderSameGraphTick(false, true, false, 0, 4, 0).store, h = LadderSameGraphTick(false, true, false, 0, 0, 4).store;
                    const bool ok = LadderSameGraphTick(false, true, false, 0, 0, 0).store, h1 = LadderSameGraphTick(false, true, false, 0, 0, 1).store;
                    check(!a && !h && ok && h1,
                          L"ladder cost rung (P718 store gate): the R-RATE1 store skips a graph planned under a cost ask or a latched hold (arm: no ask, no hold -> stored)",
                          std::format(L"ask {} hold {} clear {} hold1 {}", a, h, ok, h1));
                }
                // P718 R3: a return to a stored rate restores its graph: steady same-graph ticks at 1.00x (graph 10) and 1.50x (graph 15),
                // back at 1.00x the recall gives graph 10; arms: the 1.00x tick ran under a cost ask (nothing stored) -> none; other settings -> none
                {
                    struct RG { int graph = 0; int settings = 0; int display = 0; };
                    auto run = [](int askAt100) {
                        std::map<int, RG> g;
                        if (LadderSameGraphTick(false, true, false, 0, askAt100, 0).store) g[100] = { 10, 1, 1 };
                        if (LadderSameGraphTick(false, true, false, 0, 0, 0).store) g[150] = { 15, 1, 1 };
                        return g;
                    };
                    const std::map<int, RG> gs = run(0), ga = run(4);
                    const RG* back = RateGraphRecall(gs, 100, 1, 1);
                    const RG* underAsk = RateGraphRecall(ga, 100, 1, 1);
                    const RG* otherS = RateGraphRecall(gs, 100, 2, 1);
                    check(back && back->graph == 10 && !underAsk && !otherS && RateGraphRecall(ga, 150, 1, 1),
                          L"ladder cost rung (P718 rate return): back at a rate stored before, its graph is restored (arms: stored under a cost ask -> none; other settings -> none)",
                          std::format(L"back {} underAsk {} otherS {}", back ? back->graph : -1, underAsk != nullptr, otherS != nullptr));
                }
            }
            check(LadderLevelSent(-1, true) == 0 && LadderLevelSent(7, true) == 2 && LadderLevelSent(7, false) == 2, L"ladder (P492): out-of-range levels clamp to 0..2 as before");
        }
        // P455: the screen-confirmed step-down (ScreenGate). The old rules above only raise a suspicion; a step-down needs
        // the renderer's own counts (frames expected by the clock against drawn + dropped in the renderer) to confirm it.
        {
            auto win = [](uint32_t expected, uint32_t drawn, bool costOver, bool transition) {
                ScrWin w; w.expected = expected; w.drawn = drawn; w.qpOk = true; w.costKnown = true; w.costOver = costOver; w.transition = transition; return w;
            };
            // (a) the 9 logged step-downs of runs r9/r10 (P454 replay: presents per 250 ms in the 2 s before each step, oldest
            // first; 29.97 x 8 at 240 Hz = 60 expected per window): with the suspicion raised every window and the cost
            // marked over budget (worst case), the screen never confirms a step-down
            const uint32_t logged[9][8] = {
                { 60, 60, 60, 60, 60, 60, 59, 28 }, { 54, 56, 56, 54, 55, 58, 59, 60 }, { 57, 54, 56, 56, 57, 60, 60, 58 },
                { 60, 60, 60, 60, 60, 58, 57, 59 }, { 56, 54, 52, 57, 60, 59, 56, 58 }, { 60, 59, 60, 58, 55, 57, 55, 57 },
                { 60, 60, 60, 60, 60, 60, 59, 59 }, { 60, 60, 60, 59, 56, 57, 59, 58 }, { 59, 59, 59, 60, 57, 57, 58, 56 } };
            int loggedSteps = 0;
            for (const auto& seq : logged) {
                ScreenGate g;
                for (uint32_t p : seq) { g.Push(win(60, p, true, false)); loggedSteps += ScreenGate::Steps(g.Decide(true, false)); }
            }
            check(loggedSteps == 0, L"screen gate: the 9 logged r9/r10 step-downs (screen at 207-238/s) are held back", std::format(L"{} step(s)", loggedSteps));
            // (b) sustained overload: 1.15x the interval (8 of 60 frames missing, 13 %), cost over budget every window
            {
                ScreenGate g; int at = 0; ScrWhy why = ScrWhy::No;
                for (int i = 1; i <= 12 && !at; ++i) { g.Push(win(60, 52, true, false)); why = g.Decide(true, false); if (ScreenGate::Steps(why)) at = i; }
                check(at >= 4 && at <= 6 && why == ScrWhy::CostAndScreen, L"screen gate: sustained overload (13 % missing, cost over) steps down in 1.0-1.5 s",
                      std::format(L"window {} ({:.2f} s), verdict {}", at, 0.25 * at, int(why)));
            }
            // (c) the catastrophic backstop: > 50 % missing for 8 windows (2 s) steps even when every window is a transition
            {
                ScreenGate g; bool at7 = false;
                for (int i = 1; i <= 8; ++i) { g.Push(win(60, 25, false, true)); if (i == 7) at7 = g.Catastrophic() || ScreenGate::Steps(g.Decide(false, false)); }
                check(!at7 && g.Catastrophic() && g.Decide(false, false) == ScrWhy::Catastrophic, L"screen gate: > 50 % missing for 2 s inside a swap steps (backstop); 1.75 s does not");
            }
            // (d) transition windows (swap overlap, quick start, < 1.5 s after a teardown) never step for 13 % missing
            {
                ScreenGate g; int steps = 0;
                for (int i = 0; i < 16; ++i) { g.Push(win(60, 52, true, true)); steps += ScreenGate::Steps(g.Decide(true, false)); }
                check(steps == 0 && g.Decide(true, false) == ScrWhy::Transition, L"screen gate: transition windows with 13 % missing never step down", std::format(L"{} step(s)", steps));
            }
            // (e) the frames the clock expects in a 250 ms window: 29.97 x 8 at 240 Hz; 2X midpoints; source frames only
            {
                const uint32_t e0 = ScrExpected(33.367, 8, 0, 240.0, 250.0), e1 = ScrExpected(33.367, 8, 1, 240.0, 250.0), e2 = ScrExpected(33.367, 8, 2, 240.0, 250.0);
                check(e0 == 60 && e1 == 15 && (e2 == 7 || e2 == 8), L"screen gate: expected frames per window at level 0 / 1 / 2 (29.97 x 8, 240 Hz)", std::format(L"{} / {} / {}", e0, e1, e2));
            }
            // P456 (h) stuck renderer counters: the filter delivers 60 frames a window, drawn and dropped stand still for 20
            // windows, the suspicion raised (and some windows not): never the backstop, every decision = today's rule (the
            // suspicion), the stream falls back after 4 unknown windows in a row, once
            {
                ScrCounters c; ScreenGate g; int trips = 0, tripAt = 0, mismatch = 0, catas = 0;
                { ScrWin w; c.Read(1000, 5, 60, w); }   // the baseline window
                for (int i = 1; i <= 20; ++i) {
                    ScrWin w; w.costKnown = true; w.costOver = true;
                    if (c.Read(1000, 5, 60, w)) { ++trips; tripAt = i; }
                    w.expected = w.qpOk && w.unknown == ScrUnknown::No ? 60 : 0;
                    g.Push(w);
                    const bool susp = i % 3 != 0;
                    const bool screenOn = !c.fallback;
                    catas += screenOn && g.Catastrophic();
                    const ScrWhy why = screenOn ? g.Decide(susp, false) : ScrWhy::No;
                    mismatch += ScrBad(screenOn, why, susp) != susp;
                }
                check(trips == 1 && tripAt == 4 && c.fallback && catas == 0 && mismatch == 0, L"screen gate: stuck renderer counters for 20 windows: no backstop, decisions = today's rule, fallback after 4 windows",
                      std::format(L"trips {} at window {}, backstop {}, decisions off today's rule {}", trips, tripAt, catas, mismatch));
            }
            // (i) a counter reset (drawn goes back): one unknown window, today's rule for it; the next window is measured again
            {
                ScrCounters c; ScreenGate g; int unknown = 0; bool resetBad = false, afterOk = false;
                int drawn = 500;
                { ScrWin w; c.Read(drawn, 0, 60, w); }
                for (int i = 1; i <= 6; ++i) {
                    drawn = i == 3 ? 10 : drawn + 60;
                    ScrWin w; c.Read(drawn, 0, 60, w); w.expected = w.qpOk && w.unknown == ScrUnknown::No ? 60 : 0;
                    g.Push(w);
                    unknown += w.unknown != ScrUnknown::No;
                    const ScrWhy why = g.Decide(true, false);
                    if (i == 3) resetBad = why == ScrWhy::Unknown && ScrBad(true, why, true) && !ScrBad(true, why, false);
                    if (i == 4) afterOk = w.qpOk && w.drawn == 60 && why == ScrWhy::NoScreenMiss;
                }
                check(unknown == 1 && resetBad && afterOk && !c.fallback, L"screen gate: a renderer counter reset gives one unknown window (today's rule), then measured again",
                      std::format(L"unknown {}, reset window today's rule {}, next measured {}", unknown, int(resetBad), int(afterOk)));
            }
            // (j) a window straddling an FG level / multiplier change (transition, expected unknown) does not count toward the
            // backstop: 7 windows > 50 % missing, the straddle, 7 more: no backstop; the 8th after the straddle: backstop
            {
                ScreenGate g; bool early = false;
                for (int i = 0; i < 7; ++i) { g.Push(win(60, 25, false, true)); early |= g.Catastrophic(); }
                ScrWin s = win(0, 40, false, true); s.unknown = ScrUnknown::Straddle; g.Push(s);
                early |= g.Catastrophic() || ScreenGate::Steps(g.Decide(true, true));
                for (int i = 0; i < 7; ++i) { g.Push(win(60, 25, false, true)); early |= g.Catastrophic(); }
                g.Push(win(60, 25, false, true));
                check(!early && g.Catastrophic() && ScrMissFrac(s) == 0.0, L"screen gate: a window straddling an FG level change never counts toward the backstop");
            }
            // (g) the per-window CSV line has as many columns as its header (a quoted reason with a comma counts once)
            {
                AdmCsvRow r; r.scr = win(60, 52, true, false); r.gate = ScrWhy::CostAndScreen; r.suspicion = 1;
                char buf[1024];
                const int len = AdmCsvLine(buf, sizeof buf, r, "down", "history pushed, judged");
                auto cols = [](const char* s) { int c = 1; bool inQ = false; for (; *s && *s != '\n'; ++s) { if (*s == '"') inQ = !inQ; else if (*s == ',' && !inQ) ++c; } return c; };
                const int hc = cols(kAdmCsvHeader), lc = len > 0 ? cols(buf) : -1;
                check(hc == lc && hc == 51 && len > 0 && len < int(sizeof buf), L"admission CSV: a line has as many columns as the header", std::format(L"header {}, line {}", hc, lc));
            }
        }
        // The replay: F5 of the 9bf476f retest (run 20261129-201916, flash clip, 8x at 240 Hz), the filter's frame log in
        // 250 ms windows (presented, late) up to the step down at 20:21:21.836 (measured, the first 9 windows); pushcore
        // held the pairs ending at source frames 123 and 124 (a flash) whole in the window before it (PushCoreStats.
        // holdFlashes 0 -> 2); full groups measured 22.9 ms of a 30.7 ms budget. Past the cut the log is at 2X, so the
        // lasting case continues the measured shape of the state at 10 s (every frame delivered one refresh late) for 2 s;
        // the short case has the late frames in the hold's two windows only (what the deferred compose should leave at most).
        {
            std::vector<AdmWin> f5 = { {53, 0}, {52, 0}, {53, 0}, {52, 0}, {53, 0}, {52, 0}, {53, 0}, {47, 30}, {49, 28} };
            std::vector<AdmWin> lasting = f5, shortStall = f5;
            for (int i = 0; i < 8; ++i) lasting.push_back({50, 50});
            for (int i = 0; i < 8; ++i) shortStall.push_back({53, 0});
            std::vector<int64_t> holds(lasting.size(), 2); for (int i = 0; i < 7; ++i) holds[size_t(i)] = 0;
            auto replay = [&](const std::vector<AdmWin>& win, const std::vector<int64_t>& hl, bool excuseOn, bool costFits, int& cutAt) {
                HoldExcuse ex; AdmWin hist[4] = {}; int n = 0; cutAt = -1;
                for (size_t i = 0; i < win.size() && cutAt < 0; ++i) {
                    const bool excused = ex.Window(hl[i], costFits) && excuseOn;
                    if (excused && win[i].late > 0) continue;   // AdmissionTick: left out, the windows before kept
                    for (int k = 3; k > 0; --k) hist[k] = hist[k - 1];
                    hist[0] = win[i]; n = std::min(4, n + 1);
                    if (AdmissionBad(hist, n, 0, false)) cutAt = int(i);
                }
            };
            int before = -1, shortCut = -1, lastCut = -1, notFit = -1, masked = -1;
            replay(lasting, holds, false, true, before);
            replay(shortStall, holds, true, true, shortCut);
            replay(lasting, holds, true, true, lastCut);
            replay(lasting, holds, true, false, notFit);
            std::vector<int64_t> noWhole(lasting.size(), 0);
            replay(lasting, noWhole, true, true, masked);
            check(before == 7, L"admission replay F5: the rules alone step down in the window of the flash hold (as measured: 30 of 236 late in 1.00 s)", std::format(L"window {}", before));
            check(shortCut < 0, L"admission replay F5: late frames only in the hold's window and the next: no step down", std::format(L"window {}", shortCut));
            check(lastCut == 9, L"admission replay F5: a stall that lasts past those two windows steps down (the excuse is bounded)", std::format(L"window {}", lastCut));
            check(notFit == 7, L"admission replay F5: when the measured cost does not fit, the same windows count as before", std::format(L"window {}", notFit));
            check(masked == 7, L"admission replay: without a pair held whole the same late windows count (masked holds never excuse)", std::format(L"window {}", masked));
            HoldExcuse ex;
            const bool a = ex.Window(-1, true), b = ex.Window(-1, true), c = ex.Window(5, true), d = ex.Window(5, true), e = ex.Window(1, true), f = ex.Window(1, true);
            check(!a && !b && !c && !d && !e && !f, L"hold excuse: no count reported, the first count (a baseline), and a new graph's smaller count excuse nothing");
            HoldExcuse g; g.Window(0, true);
            const bool h1 = g.Window(1, true), h2 = g.Window(1, true), h3 = g.Window(1, true);
            check(h1 && h2 && !h3, L"hold excuse: the hold's window and the next, never a third");
        }
        // Round 14 (F3-mixed, W11 run 20261130-235759): the old graph's last 1 s (50 of 252 late: the measured step down in
        // the reload's drain), then the reload, then the new graph's windows (60 presented, none late: the x10 graph that
        // follows). The windows the new graph spends at 2X midpoints: with the level kept (before round 14) the step up
        // waits for four clean windows (AdmissionTick's m_admGood >= 4); a reload's new graph starts at full groups.
        {
            auto newGraphReduced = [&](bool keepLevel) {
                const AdmWin old[4] = { { 50, 13 }, { 51, 12 }, { 50, 13 }, { 51, 12 } };
                AdmWin hist[4] = {}; int n = 0, level = 0;
                for (const AdmWin& w : old) {
                    for (int k = 3; k > 0; --k) hist[k] = hist[k - 1];
                    hist[0] = w; n = std::min(4, n + 1);
                    if (AdmissionBad(hist, n, level, false) && level < 2) { ++level; n = 0; }
                }
                const int stepped = level;
                const AdmNewGraph ng = AdmissionNewGraph(level);
                int good = 0, reduced = 0;
                if (!keepLevel) { level = ng.level; good = ng.good; }
                for (int i = 0; i < 12; ++i) {   // 3 s of clean windows; full groups fit (the step up's other condition)
                    if (level > 0) ++reduced;
                    good = good + 1;
                    if (level > 0 && good >= 4) { --level; good = 0; }
                }
                return std::pair<int, int>(stepped, reduced);
            };
            const auto kept = newGraphReduced(true), fresh = newGraphReduced(false);
            check(kept.first == 1 && fresh.first == 1, L"admission replay F3: the old graph's measured windows step down to the 2X midpoints", std::format(L"level {}", fresh.first));
            check(kept.second >= 4, L"admission replay F3: a kept level stays on the new graph for four windows (the measured 1.4-1.6 s)", std::format(L"{} windows", kept.second));
            check(fresh.second == 0, L"admission: a reload's new graph starts at full groups (its own windows decide)", std::format(L"{} windows at 2X", fresh.second));
            const AdmNewGraph ng = AdmissionNewGraph(2);
            check(ng.level == 0 && ng.grace == 2 && ng.histN == 0 && ng.good == 0, L"admission: a reload's new graph: full groups, two grace windows, no history from the old graph");
        }
        // P278 (P274 run B, P275 diagnosis): a seamless swap's overlap. The playing graph's 250 ms windows at full groups
        // (AdmissionTick's order: a window SwapExcused leaves out is not pushed into the history); open = the swap is
        // open in that window, ms = time from the swap's start at the window's tick. Returns the window that steps down
        // (-1: none) and the number of windows left out.
        {
            struct SwapWin { AdmWin w; bool open; double ms; };
            auto swapReplay = [&](const std::vector<SwapWin>& v, bool fits, int& excused, uint32_t& lateSum, uint32_t& allSum) {
                AdmWin hist[4] = {}; int n = 0; excused = 0; lateSum = allSum = 0;
                for (size_t i = 0; i < v.size(); ++i) {
                    if (SwapExcused(v[i].open, v[i].ms, fits, v[i].w.pres, v[i].w.late)) { ++excused; continue; }
                    for (int k = 3; k > 0; --k) hist[k] = hist[k - 1];
                    hist[0] = v[i].w; n = std::min(4, n + 1);
                    if (AdmissionBad(hist, n, 0, false)) {
                        for (int k = 0; k < n; ++k) { lateSum += hist[k].late; allSum += hist[k].pres + hist[k].late; }
                        return int(i);
                    }
                }
                return -1;
            };
            const AdmWin clean = { 54, 0 }, mild = { 50, 10 }, severe = { 20, 30 };
            auto mildRun = [&](bool open, double ms0) {   // 3 clean windows, then 4 mild ones (10 of 60 late: 2-4 ms late frames)
                std::vector<SwapWin> v = { { clean, false, -1 }, { clean, false, -1 }, { clean, false, -1 } };
                for (int i = 0; i < 4; ++i) v.push_back({ mild, open, open ? ms0 + 250.0 * i : -1 });
                return v;
            };
            int ex = 0; uint32_t l = 0, a = 0;
            const int cutA = swapReplay(mildRun(true, 250.0), true, ex, l, a);
            check(cutA < 0 && ex == 4, L"admission, swap (P278): mild late windows while the swap opens, cost fits: not counted", std::format(L"cut {}, {} window(s) left out", cutA, ex));
            std::vector<SwapWin> sev = { { clean, false, -1 }, { clean, false, -1 }, { clean, false, -1 }, { severe, true, 250.0 } };
            const int cutB = swapReplay(sev, true, ex, l, a);
            check(cutB == 3 && ex == 0, L"admission, swap (P278): a severe window during the swap still steps down at once", std::format(L"cut {}, {} left out", cutB, ex));
            const int cutC = swapReplay(mildRun(true, 250.0), false, ex, l, a);
            check(cutC == 5 && ex == 0, L"admission, swap (P278): when the measured cost does not fit, the normal rules apply", std::format(L"cut {}, {} left out", cutC, ex));
            const int cutD = swapReplay(mildRun(false, -1), true, ex, l, a);
            check(cutD == 5 && ex == 0, L"admission, swap (P278): no swap open: the same mild windows step down as before", std::format(L"cut {}, {} left out", cutD, ex));
            const int cutE = swapReplay(mildRun(true, 2250.0), true, ex, l, a);
            check(cutE == 5 && ex == 0, L"admission, swap (P278): more than 2 s after the swap started: the normal rules apply", std::format(L"cut {}, {} left out", cutE, ex));
            check(SwapExcused(true, 2000.0, true, 50, 10) && !SwapExcused(true, 2001.0, true, 50, 10) && !SwapExcused(true, -1.0, true, 50, 10) && !SwapExcused(true, 250.0, true, 54, 0),
                  L"admission, swap (P278): the excuse ends 2 s (8 windows) after the swap's start; a clean window is no excuse");
            // P274 run B (10X at 24 fps, 03:34:36.105): three clean windows, then the window at swap +240 ms with 32 late
            // + 1 dropped of 53 presented; full groups measured 30.3 ms against the budget 38.4 ms
            const bool bFits = 30.3 <= 38.4;
            const std::vector<SwapWin> runB = { { { 54, 0 }, false, -1 }, { { 54, 0 }, false, -1 }, { { 54, 0 }, false, -1 }, { { 53, 33 }, true, 240.0 } };
            const int cutF = swapReplay(runB, bFits, ex, l, a);
            check(cutF < 0 && ex == 1, L"admission replay P274 B: 33 of 248 late in 1.00 s during the swap (30.3 of 38.4 ms): not counted", std::format(L"cut {}, {} left out", cutF, ex));
            std::vector<SwapWin> runBNoSwap = runB; runBNoSwap.back().open = false; runBNoSwap.back().ms = -1;
            const int cutG = swapReplay(runBNoSwap, bFits, ex, l, a);
            check(cutG == 3 && l == 33 && a == 248, L"admission replay P274 B: the same windows with no swap step down to 2X as before (33 of 248)", std::format(L"cut {}, {} of {}", cutG, l, a));
        }
        // P282: the swap trace's shadow rules (no behaviour change: trace only) and the handover's level decision
        {
            // the shadow = the real rules without the swap excuse: the P278 mild run with no swap steps down at the same window
            AdmShadow sh; int cutS = -1;
            const AdmWin mr[7] = { { 54, 0 }, { 54, 0 }, { 54, 0 }, { 50, 10 }, { 50, 10 }, { 50, 10 }, { 50, 10 } };
            for (int i = 0; i < 7 && cutS < 0; ++i) if (sh.Window(mr[i].pres, mr[i].late) == AdmCf::StepDown) cutS = i;
            check(cutS == 5 && sh.level == 1 && sh.n == 0 && sh.grace == 2, L"admission trace (P282): the shadow rules step down where the real rules do (mild run, window 5)", std::format(L"cut {}, level {}", cutS, sh.level));
            // P281 run 5 (inference there: two windows lost to the busy try-lock): a clean window, 52 of 104 and 35 of 89
            // lost, then 29 of 84: as designed (every window) steps down to 2X on the second lost one; as built (the lost
            // windows not judged) keeps full groups
            AdmShadow built, designed;
            const AdmWin r5[4] = { { 54, 0 }, { 52, 52 }, { 54, 35 }, { 55, 29 } };
            const bool lost[4] = { false, true, true, false };
            AdmCf bLast = AdmCf::Keep, dAt2 = AdmCf::Keep;
            for (int i = 0; i < 4; ++i) {
                const AdmCf d = designed.Window(r5[i].pres, r5[i].late);
                if (i == 2) dAt2 = d;
                if (!lost[i]) bLast = built.Window(r5[i].pres, r5[i].late);
            }
            check(dAt2 == AdmCf::StepDown && std::string(AdmCfText(dAt2, 1)) == "step down to 2X", L"admission trace (P282): run 5 as designed (no window lost): step down to 2X at 35 of 89", std::format(L"level {}", designed.level));
            check(bLast == AdmCf::Keep && built.level == 0 && std::string(AdmCfText(bLast, built.level)) == "keep (full groups)", L"admission trace (P282): run 5 as built (two windows lost to the lock): keep full groups", std::format(L"level {}", built.level));
            // seeded from a level-1 history; the retire's reset gives the new graph full groups and two grace windows
            AdmShadow sd; const AdmWin seedHist[4] = { { 54, 0 }, { 54, 0 }, {}, {} };
            sd.Seed(seedHist, 2, 0, 1); sd.NewGraph();
            const AdmCf g1 = sd.Window(50, 10);
            check(sd.level == 0 && g1 == AdmCf::GraceLeftOut && sd.grace == 1 && sd.n == 0, L"admission trace (P282): after the retire the shadow starts at full groups; a mild grace window is left out");
            check(AdmCfText(AdmCf::StepDown, 2) == std::string("step down to no generated frames") && AdmCfText(AdmCf::Keep, 1) == std::string("keep (2X)"), L"admission trace (P282): verdicts in plain words");
            // A4: run 5's "35 of 88" window (53 delivered, 35 late, 1 dropped): the rules count 39.8 %, the true share is 35 of 54
            const double rs = RulesLateShare(53, 35), ts = TrueLateShare(53, 35, 1);
            check(std::abs(rs - 35.0 / 88.0) < 1e-9 && std::abs(ts - 35.0 / 54.0) < 1e-9 && TrueLateShare(0, 0, 0) < 0, L"admission trace (P282): true late share 35 of 54 (64.8 %) next to the rules' 35 of 88 (39.8 %)",
                  std::format(L"{:.1f} % / {:.1f} %", rs * 100, ts * 100));
            check(SwapTraceSpan(true, -1) && SwapTraceSpan(false, 0) && SwapTraceSpan(false, 2000) && !SwapTraceSpan(false, 2001) && !SwapTraceSpan(false, -1) && kSwapTraceLines == 24,
                  L"admission trace (P282): the span is the swap open plus 2 s after its end; at most 24 lines per swap");
            // item 2: TrySwapHandover's level decision (AdmissionAtHandover, moved there unchanged): a swap starting while
            // the old graph runs 2X (level 1): the new graph's first submit carries level 0 and one line is logged
            const AdmHandover h1 = AdmissionAtHandover(true, 1), h0 = AdmissionAtHandover(true, 0), h2 = AdmissionAtHandover(true, 2), hOff = AdmissionAtHandover(false, 1);
            check(h1.submitLevel == 0 && h1.changed && h1.line && std::string(h1.line) == "FG admission: the new graph starts at full groups at handover (the old graph ran 2X midpoints only)",
                  L"admission handover (P282): old graph at 2X -> the new graph's first submit at full groups, one line 'the new graph starts at full groups at handover'");
            check(h0.submitLevel == 0 && !h0.changed && !h0.line, L"admission handover (P282): old graph at full groups -> level 0, no line");
            check(h2.submitLevel == 0 && h2.changed && h2.line && std::string(h2.line).find("no generated frames") != std::string::npos, L"admission handover (P282): old graph at no generated frames -> full groups, one line");
            check(hOff.submitLevel < 0 && !hOff.changed && !hOff.line, L"admission handover (P282): admission off -> the submit's level is left as it was, no line");
            // the trace lines themselves (AdmissionTick formats them with SwapTraceLine): run 5's lost window and the
            // as-designed step down, printed for the notes
            const std::string tl1 = SwapTraceLine({ 846.0, "before handover", "skipped: the core lock was busy (this window is lost)", 52, 52, 3, 0, 0, false, "window lost (not judged)", "keep (full groups)" });
            const std::string tl2 = SwapTraceLine({ 1098.0, "before handover", "skipped: the core lock was busy (this window is lost)", 54, 35, 0, 0, 0, false, "window lost (not judged)", "step down to 2X" });
            const std::string tl3 = SwapTraceLine({ 1350.0, "before handover", "history pushed, keep", 55, 29, 0, 0, 0, false, "keep (full groups)", "grace window, left out" });
            for (const std::string* s : { &tl1, &tl2, &tl3 }) wprintf(L"    %hs\n", s->c_str());
            check(tl1.rfind("FG admission trace: +846 ms before handover: skipped: the core lock was busy", 0) == 0 && tl2.find("true late share 64.8 % (35 of 54)") != std::string::npos
                      && tl2.find("as designed: step down to 2X") != std::string::npos && tl3.find("swap excuse no") != std::string::npos,
                  L"admission trace (P282): trace lines start with 'FG admission trace:' and carry the true late share and both counterfactuals");
        }
        // P289: graph overlap (handover..retire, quick handover..quick retire) left out; the quick retire resets the level;
        // the swap excuse runs from the swap's start to its handover, at most 3.5 s
        {
            // item 1, P285 run 1: a step down 46 ms after the swap's handover, full groups -1 (the new graph has no measured
            // groups, so the excuse cannot apply): logged "34 of 245 generated frames late in 1.00 s", trace +1862 "47 delivered,
            // 33 late (5 dropped)"; the three windows before it (excused ones are not in the history) carry the other 1 late
            // of 165 (their split is illustrative). The old rules step down (four-window 12 %); now the window is left out
            AdmShadow oldRules;
            oldRules.Window(55, 0); oldRules.Window(55, 0); oldRules.Window(54, 1);
            const AdmCf o1 = oldRules.Window(47, 33);
            const char* w1 = AdmissionOverlapLeftOut(true, true);
            const bool exc1 = SwapExcusedBeforeHandover(true, true, 1862.0, false, 47, 33);
            check(o1 == AdmCf::StepDown && w1 && std::string(w1) == "left out: handover..retire (the old graph's last frames, the new graph's level)" && !exc1,
                  L"admission overlap (P289): P285 run 1, 46 ms after the swap handover, cost -1, 34 of 245 in 1 s: left out (old rules: step down to 2X)");
            check(AdmissionOverlapLeftOut(true, true) == w1 &&!AdmissionOverlapLeftOut(false, true) && !AdmissionOverlapLeftOut(false, false),
                  L"admission overlap (P289): left out only while the old graph is attached (mild or severe alike); none attached -> the normal rules");
            // P302 (P299 review 5): the left-out span is capped in time from the handover (3500 ms, the swap excuse's cap)
            check(AdmissionOverlapLeftOut(true, true, 46.0) && AdmissionOverlapLeftOut(true, false, 3499.0) && AdmissionOverlapLeftOut(true, true, -1.0) &&
                  !AdmissionOverlapLeftOut(true, true, 3500.0) && !AdmissionOverlapLeftOut(true, false, 9000.0) &&
                  AdmissionOverlapPastCap(true, 3500.0) && !AdmissionOverlapPastCap(false, 9000.0) && !AdmissionOverlapPastCap(true, 1500.0) && kOverlapLeftOutCapMs == 3500.0,
                  L"admission overlap (P302): left out up to 3500 ms after the handover; a stuck overlap past it is judged by the normal rules");
            // P302 (P299 review 6a): the Deliver-stall span tag names a quick start apart from a swap
            check(SwapSpanTag(true, 412.4) == ", quick start +412 ms" && SwapSpanTag(false, 1862.0) == ", swap +1862 ms",
                  L"Deliver-stall line (P302): \"quick start +N ms\" in a quick start's overlap, \"swap +N ms\" in a swap");
            // item 1 + 2, P285 run 6: a step down 18 ms after the QUICK handover (cost -1) kept 2X for 3079 ms (the quick retire
            // did not reset). Now: the window is left out; and a quick graph that had stepped down hands the full graph full
            // groups at its retire (history and clean count reset, the quick start's grace stays), with one line
            const char* w6 = AdmissionOverlapLeftOut(true, false);
            check(w6 && std::string(w6) == "left out: quick handover..quick retire (the quick graph's last frames, the full graph's level)",
                  L"admission overlap (P289): P285 run 6, 18 ms after the quick handover, cost -1: left out");
            const AdmQuickRetire q1 = AdmissionAtQuickRetire(true, 1, 3, 2), q0 = AdmissionAtQuickRetire(true, 0, 3, 2), q2 = AdmissionAtQuickRetire(true, 2, 1, 0), qOff = AdmissionAtQuickRetire(false, 1, 3, 2);
            check(q1.level == 0 && q1.histN == 0 && q1.good == 0 && q1.changed && q1.line
                      && std::string(q1.line) == "FG admission: the full graph starts at full groups at the quick graph's retire (the quick graph's windows had stepped down to 2X midpoints only)",
                  L"admission quick retire (P289): quick graph at 2X -> the full graph at full groups, history reset, one line");
            check(q0.level == 0 && q0.histN == 0 && !q0.changed && !q0.line, L"admission quick retire (P289): already full groups -> history reset, no line");
            check(q2.level == 0 && q2.changed && q2.line && std::string(q2.line).find("no generated frames") != std::string::npos, L"admission quick retire (P289): no generated frames -> full groups, one line");
            check(qOff.level == 1 && qOff.histN == 3 && qOff.good == 2 && !qOff.changed && !qOff.line, L"admission quick retire (P289): admission off -> nothing changes");
            // item 3: the excuse from the swap's start to the handover, at most 3.5 s (measured swaps 1563-2864 ms); cost fits,
            // not severe, as before
            check(SwapExcusedBeforeHandover(true, false, 2864.0, true, 50, 10) && SwapExcusedBeforeHandover(true, false, 3500.0, true, 50, 10)
                      && !SwapExcusedBeforeHandover(true, false, 3501.0, true, 50, 10) && !SwapExcusedBeforeHandover(true, true, 1000.0, true, 50, 10),
                  L"admission swap excuse (P289): start..handover up to 3500 ms (2864 and 3500 excused; 3501 or after the handover not)");
            check(!SwapExcusedBeforeHandover(true, false, 1000.0, false, 50, 10) && !SwapExcusedBeforeHandover(true, false, 1000.0, true, 30, 50)
                      && !SwapExcusedBeforeHandover(false, false, 1000.0, true, 50, 10) && !SwapExcusedBeforeHandover(true, false, 1000.0, true, 54, 0),
                  L"admission swap excuse (P289): cost not fitting, severe, no swap or a clean window -> not excused (as P278)");
            // P278's span on the same numbers, for the record: 2864 ms was outside its fixed 2 s
            check(!SwapExcused(true, 2864.0, true, 50, 10) && SwapExcused(true, 2864.0, true, 50, 10, kSwapExcuseBeforeHandoverMs),
                  L"admission swap excuse (P289): a 2864 ms swap's late window: P278's 2 s span counted it, the new span excuses it");
            // P351 (P349 (2)): the busy-lock fallback's swap excuse: only with the live swap flags open (before the
            // handover) and the last locked cost figures at most 1 s old (r5-02's trace: live open +111 ms, last locked
            // full groups 21.6 ms against budget 30.7 ms); otherwise no excuse, real lateness counts
            check(BusyLockSwapExcuse(true, false, 111.0, 759.0, 21.6, 30.7, 52, 10) == BusySwapPath::Excused
                      && BusyLockSwapExcuse(true, false, 865.0, 1000.0, 21.6, 30.7, 51, 38) == BusySwapPath::Excused,
                  L"admission busy lock (P351): live swap open + last locked costs <= 1 s old and fitting -> swap excuse applies");
            check(BusyLockSwapExcuse(true, false, 111.0, 1001.0, 21.6, 30.7, 52, 10) == BusySwapPath::CostsStale
                      && BusyLockSwapExcuse(true, false, 111.0, -1.0, 21.6, 30.7, 52, 10) == BusySwapPath::CostsStale
                      && BusyLockSwapExcuse(true, false, 111.0, 500.0, -1.0, 30.7, 52, 10) == BusySwapPath::CostsStale,
                  L"admission busy lock (P351): costs older than 1 s (or never, or none measured) -> no swap excuse");
            check(BusyLockSwapExcuse(false, false, -1.0, 500.0, 21.6, 30.7, 52, 10) == BusySwapPath::NoLiveSwap
                      && BusyLockSwapExcuse(false, false, 111.0, 500.0, 21.6, 30.7, 52, 10) == BusySwapPath::NoLiveSwap
                      && BusyLockSwapExcuse(true, true, 111.0, 500.0, 21.6, 30.7, 52, 10) == BusySwapPath::NoLiveSwap,
                  L"admission busy lock (P351): no live swap (or already handed over, as the quick start) -> no swap excuse");
            check(BusyLockSwapExcuse(true, false, 111.0, 500.0, 31.0, 30.7, 52, 10) == BusySwapPath::NotExcused
                      && BusyLockSwapExcuse(true, false, 111.0, 500.0, 21.6, 30.7, 5, 40) == BusySwapPath::NotExcused
                      && BusyLockSwapExcuse(true, false, 3501.0, 500.0, 21.6, 30.7, 52, 10) == BusySwapPath::NotExcused
                      && BusyLockSwapExcuse(true, false, 111.0, 500.0, 21.6, 30.7, 52, 0) == BusySwapPath::NotExcused,
                  L"admission busy lock (P351): the excuse's own rules still hold (cost over budget, severe, past 3.5 s, clean -> no excuse)");
            // replay of a swap: mild windows before the handover (excused), a severe window between handover and retire (left
            // out), then the retire's reset: the level stays full groups throughout; the old rules (no excuse, no overlap
            // rule) step down twice
            struct W { AdmWin w; double ms; bool handedOver; };
            const W sw[6] = { { { 54, 0 }, 250, false }, { { 50, 10 }, 1000, false }, { { 50, 10 }, 1250, false }, { { 50, 10 }, 1500, false }, { { 53, 54 }, 1880, true }, { { 50, 10 }, 2700, false } };
            AdmShadow real, old;
            int realDowns = 0, oldDowns = 0, left = 0, excused = 0;
            for (int i = 0; i < 6; ++i) {
                if (i == 5) real.NewGraph();   // the retire (between the last two windows)
                if (old.Window(sw[i].w.pres, sw[i].w.late) == AdmCf::StepDown) ++oldDowns;
                if (AdmissionOverlapLeftOut(sw[i].handedOver, true)) { ++left; continue; }
                if (i < 5 && SwapExcusedBeforeHandover(true, sw[i].handedOver, sw[i].ms, true, sw[i].w.pres, sw[i].w.late)) { ++excused; continue; }
                if (real.Window(sw[i].w.pres, sw[i].w.late) == AdmCf::StepDown) ++realDowns;
            }
            check(realDowns == 0 && real.level == 0 && left == 1 && excused == 3 && oldDowns >= 1, L"admission overlap (P289): swap replay: 3 excused, 1 left out after the handover, full groups throughout",
                  std::format(L"steps {} (old rules {}), left out {}, excused {}", realDowns, oldDowns, left, excused));
            // item 4: the trace covers the quick start's overlap with the same line format (window counts illustrative)
            const std::string tq = SwapTraceLine({ 18.0, "after quick handover", w6, 53, 54, 1, 1, 8, false, "step down to 2X", "step down to 2X" });
            wprintf(L"    %hs\n", tq.c_str());
            check(tq.rfind("FG admission trace: +18 ms after quick handover: left out: quick handover..quick retire", 0) == 0, L"admission trace (P289): the quick start's overlap is traced in the same line format");
        }
        // P291: the idle quick graph parked through a seamless swap (pm::ParkedGraph, the filter's second retired slot).
        // The filter's slot moves (TryStartSwap / RetireOld / CloseRetired / AbandonSwap / DoReload / DeviceLost) replay here
        // with counted releases; pushcore, the close threads and the filter wiring itself are not exercised
        {
            struct G { int id; };
            G quick{ 1 }, oldFull{ 2 }, other{ 3 };
            std::map<int, int> rel;   // releases per graph
            auto release = [&](G* g) { if (g) ++rel[g->id]; };
            // a swap with a retire: start parks (nothing released), retire releases it once, the old graph takes the retired slot
            {
                rel.clear(); ParkedGraph<G> pk; G* retired = &quick;
                release(pk.Park(retired));
                const bool startOk = rel.empty() && retired == nullptr && pk.Has();
                retired = &oldFull;                 // RetireOld: the old full graph is parked in the retired slot
                release(pk.Take());                 // ... and the quick graph goes after the hand-over
                release(pk.Take());                 // a second retire path finds nothing
                check(startOk && rel[1] == 1 && rel.size() == 1 && !pk.Has() && retired == &oldFull,
                      L"parked quick graph (P291): kept through the swap's start, released once after the retire; the old graph stays idle");
            }
            // stop / flush / seek / pause mid-swap (CloseRetired): both slots released, each once; a later retire releases nothing
            {
                rel.clear(); ParkedGraph<G> pk; G* retired = &quick;
                release(pk.Park(retired));
                auto closeRetired = [&] { release(pk.Take()); release(retired); retired = nullptr; };
                closeRetired();                      // flush mid-swap (before the handover)
                closeRetired();                      // the file closes afterwards
                release(pk.Take());                  // the swap's retire after the flush
                const bool flushOk = rel[1] == 1 && rel.size() == 1;
                rel.clear(); ParkedGraph<G> pk2; G* r2 = &quick;
                release(pk2.Park(r2));
                r2 = &oldFull;                       // the old graph retired into the slot, then the stop
                release(pk2.Take()); release(r2); r2 = nullptr; release(pk2.Take());
                check(flushOk && rel[1] == 1 && rel[2] == 1 && rel.size() == 2,
                      L"parked quick graph (P291): stop / flush mid-swap release both slots, each once");
            }
            // no double release: abandoned swap -> back to the retired slot; taken slot -> handed back; double park; device lost
            {
                rel.clear(); ParkedGraph<G> pk; G* retired = &quick;
                release(pk.Park(retired));
                release(pk.Unpark(retired));         // AbandonSwap: back into the empty retired slot
                const bool backOk = rel.empty() && retired == &quick && !pk.Has();
                release(pk.Unpark(retired));         // a second abandon: nothing parked
                release(retired); retired = nullptr; // the rebuild closes it first (DoReload)
                const bool abandonOk = backOk && rel[1] == 1 && rel.size() == 1;
                rel.clear(); ParkedGraph<G> pk2; G* r2 = &quick;
                release(pk2.Park(r2)); r2 = &other;
                release(pk2.Unpark(r2));             // retired slot taken: the parked one comes back for release
                release(r2); r2 = nullptr;
                const bool takenOk = rel[1] == 1 && rel[3] == 1 && rel.size() == 2 && !pk2.Has();
                rel.clear(); ParkedGraph<G> pk3; G* r3 = &quick;
                release(pk3.Park(r3)); r3 = &other;
                release(pk3.Park(r3));               // a second park hands the first back (not expected)
                G* none = nullptr; release(pk3.Park(none));   // nothing retired: nothing parked, nothing released
                release(pk3.Take()); release(pk3.Take());     // device lost: one synchronous close
                const bool parkOk = rel[1] == 1 && rel[3] == 1 && rel.size() == 2;
                check(abandonOk && takenOk && parkOk,
                      L"parked quick graph (P291): no double release (abandon, taken slot, second park, device lost)");
            }
            // P293: PUSHMPC_PARKED_RELEASE=quiet: the swap's retire releases nothing; each quiet moment releases once
            {
                bool retireNone = true, onceEach = true;
                for (int m = 0; m < 5; ++m) {   // pause, seek, the file closes, video memory short, device lost
                    rel.clear(); ParkedGraph<G> pk; G* retired = &quick;
                    release(pk.Park(retired));
                    retired = &oldFull;
                    release(pk.TakeAtRetire(true));            // RetireOld in quiet mode
                    retireNone = retireNone && rel.empty() && pk.Has();
                    release(pk.Take()); release(pk.Take());    // the quiet moment (CloseRetired), then a later one
                    onceEach = onceEach && rel[1] == 1 && rel.size() == 1 && !pk.Has();
                }
                rel.clear(); ParkedGraph<G> pk; G* retired = &quick;
                release(pk.Park(retired)); release(pk.TakeAtRetire(false)); release(pk.TakeAtRetire(false));
                check(retireNone, L"parked quick graph (P293, quiet mode): not released at the swap's retire");
                check(onceEach, L"parked quick graph (P293, quiet mode): released once at pause / seek / file close / low video memory / device loss");
                check(rel[1] == 1 && rel.size() == 1, L"parked quick graph (P293, retire mode): released once at the swap's retire (unchanged)");
            }
            // P302 (P299 review 7): quiet mode, a second swap before any quiet moment: the graph parked from the first swap is
            // NOT released at the second swap's start; it goes at the second swap's retire; the newest stays for the quiet moment
            {
                rel.clear(); ParkedGraph<G> pk; G* retired = &quick;
                release(pk.Park(retired, true));                       // swap 1 start: the quick graph parked
                retired = &oldFull;                                    // swap 1 retire: its old graph takes the retired slot
                while (G* g = pk.TakeAtRetire(true)) release(g);       // quiet: nothing
                const bool s1 = rel.empty() && pk.Has() && !pk.HasOlder();
                release(pk.Park(retired, true));                       // swap 2 start: nothing released here
                const bool s2Start = rel.empty() && retired == nullptr && pk.HasOlder();
                retired = &other;                                      // swap 2 retire
                while (G* g = pk.TakeAtRetire(true)) release(g);       // the older one (the quick graph) goes now, once
                const bool s2Retire = rel[1] == 1 && rel.size() == 1 && pk.Has() && !pk.HasOlder();
                while (G* g = pk.Take()) release(g);                   // the quiet moment: swap 1's old graph
                while (G* g = pk.Take()) release(g);
                check(s1 && s2Start && s2Retire && rel[1] == 1 && rel[2] == 1 && rel.size() == 2 && !pk.Has(),
                      L"parked graph (P302, quiet mode): a graph parked from the previous swap is not closed at the next swap's start; released at its retire, each once");
                // an abandoned second swap: the newest back into the retired slot, the older one released (once)
                rel.clear(); ParkedGraph<G> pa; G* ra = &quick;
                release(pa.Park(ra, true)); ra = &oldFull; release(pa.Park(ra, true));
                while (G* g = pa.Unpark(ra)) release(g);
                check(rel[1] == 1 && rel.size() == 1 && ra == &oldFull && !pa.Has(),
                      L"parked graph (P302, quiet mode): an abandoned swap puts the newest back and releases the older one once");
            }
        }
        wprintf(L"  round 6: %d failed\n", routeFails);
    }
    // ---- P71: robustness ports from Veyra 2.2.3 (P68 compare.md #3, #7) ----
    int p71Fails = 0;
    {
        wprintf(L"\n[P71: seek warm-up, Deliver lead per display, VFR late rule]\n");
        auto check = [&](bool ok, const std::wstring& what, const std::wstring& detail = L"") {
            wprintf(L"  %-74ls [%ls]%ls%ls\n", what.c_str(), ok ? L"PASS" : L"FAIL", detail.empty() ? L"" : L"  ", detail.c_str()); p71Fails += ok ? 0 : 1; };
        // R2, seek storm: 20 seeks while playing a 4K VFG High 3X stream (the Veyra 2.2.3 numbers: a cold group 74-80 ms,
        // 39 ms steady), 12 pairs between seeks (0.5 s at 23.976). pushcore's cost window (the p95 of what it keeps) with
        // the cold groups kept out (cold_groups.h) and without (the mutation, the rule before P71).
        {
            auto storm = [&](bool gate, int& kept, int& cold, double& p95, int& seedOnly) {
                pushmpc::ColdGroups cg; std::vector<double> win; kept = cold = seedOnly = 0;
                cg.Start();   // the graph's first frame
                for (int seek = 0; seek < 20; ++seek) {
                    if (seek) cg.Start();   // the flush
                    for (int k = 0; k < 12; ++k) {
                        const bool seed = k == 0;   // the reset pair evaluates one seed group (decisionOf 3): never in the window
                        if (seed) { ++seedOnly; continue; }
                        const bool isCold = cg.Take(true) && gate;   // the mutation runs the count but keeps every group
                        const double ms = (k <= 2 ? 77.0 : 39.0) + 0.1 * (k % 3);   // groups 1 and 2 after the seed run cold
                        if (isCold) { ++cold; continue; }
                        win.push_back(ms); ++kept;
                    }
                }
                std::sort(win.begin(), win.end());
                p95 = win.empty() ? -1 : win[std::min(win.size() - 1, size_t(win.size() * 0.95))];
            };
            int kept = 0, cold = 0, seeds = 0, keptM = 0, coldM = 0, seedsM = 0; double p95 = 0, p95M = 0;
            storm(true, kept, cold, p95, seeds);
            storm(false, keptM, coldM, p95M, seedsM);
            check(cold == 40 && kept == 20 * 9, L"seek storm: the first 2 groups after each of 20 flushes are cold, every steady group between seeks counts",
                  std::format(L"{} cold, {} counted, {} seed pairs", cold, kept, seeds));
            check(p95 < 40.0 && p95M > 70.0, L"seek storm: the cost window's p95 stays at the steady 39 ms (the old rule: the cold groups' 77 ms)",
                  std::format(L"p95 {:.1f} ms (old rule {:.1f} ms)", p95, p95M));
            pushmpc::ColdGroups cg; cg.Start();
            const bool a = cg.Take(false), b = cg.Take(true), c = cg.Take(false), d = cg.Take(true), e = cg.Take(true);
            check(!a && b && !c && d && !e, L"cold groups: pairs without generated frames do not use up the count; two groups, never a third");
        }
        // R2, the seek's grace windows: a seek while playing gets no Run. The windows after the flush with the cold groups'
        // late frames (3X: 2 generated frames per pair, 6 pairs in a 250 ms window; the 2 cold groups and the queue behind
        // them make 4-5 of 12 late in the first two windows), then clean ones. Without grace: a step down per seek.
        {
            auto seeks = [&](int graceOnSeek, int& downs) {
                AdmWin hist[4] = {}; int n = 0, level = 0; downs = 0;
                for (int seek = 0; seek < 20; ++seek) {
                    n = 0;   // AdmissionTick's flush branch: the history restarts
                    int grace = graceOnSeek;
                    const AdmWin w[6] = { { 7, 5 }, { 8, 4 }, { 12, 0 }, { 12, 0 }, { 12, 0 }, { 12, 0 } };
                    for (const AdmWin& x : w) {
                        if (grace > 0) { --grace; if (!GraceSevere(x.pres, x.late)) { n = 0; continue; } }
                        for (int k = 3; k > 0; --k) hist[k] = hist[k - 1];
                        hist[0] = x; n = std::min(4, n + 1);
                        if (AdmissionBad(hist, n, level, false)) { ++downs; n = 0; }
                    }
                }
            };
            int withGrace = 0, without = 0;
            seeks(kSeekGraceWindows, withGrace);
            seeks(0, without);
            check(withGrace == 0 && without == 20, L"seek storm: the cold groups' late windows after a seek step nothing down (without grace: every seek)",
                  std::format(L"{} step downs (no grace: {})", withGrace, without));
            check(GraceSevere(6, 7) && !GraceSevere(7, 5) && !GraceSevere(2, 5), L"grace: a severe window (>= 6 late and more than half) still counts");
        }
        // R3, the Deliver lead from the exact refresh of the window's display (half a period - 0.4 ms)
        {
            const int l60 = LeadUsFor(60.0), l5994 = LeadUsFor(60000.0 / 1001.0), l240 = LeadUsFor(240.016), l144 = LeadUsFor(144.0);
            check(l60 == 7933 && l5994 == 7941 && l240 == 1683 && l144 == 3072, L"Deliver lead: half a refresh period - 0.4 ms at the exact rate",
                  std::format(L"60 Hz {} us, 59.94 Hz {} us (the old integer 59 Hz: {} us), 240.016 Hz {} us, 144 Hz {} us", l60, l5994, std::max(0, int(500000.0 / 59) - 400), l240, l144));
            check(LeadUsFor(0) == 7933 && LeadUsFor(std::nan("")) == 7933 && LeadUsFor(1.0) == 7933 && LeadUsFor(1e9) == 0, L"Deliver lead: no rate read (0, not a number, 1 Hz) gives 60 Hz; never below 0");
            // every display of this machine: a hidden window placed on it, QueryDisplay(window) reads that display's rate
            // (the primary's was used for all before P71)
            struct Mon { HMONITOR h; RECT r; std::wstring dev; };
            std::vector<Mon> mons;
            EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR h, HDC, LPRECT r, LPARAM lp) -> BOOL {
                MONITORINFOEXW mi = {}; mi.cbSize = sizeof(mi); GetMonitorInfoW(h, &mi);
                reinterpret_cast<std::vector<Mon>*>(lp)->push_back({ h, *r, mi.szDevice }); return TRUE; }, reinterpret_cast<LPARAM>(&mons));
            int same = 0, asked = 0;
            std::wstring seen;
            for (const Mon& m : mons) {
                DEVMODEW dm0 = {}; dm0.dmSize = sizeof(dm0);
                if (!EnumDisplaySettingsW(m.dev.c_str(), ENUM_CURRENT_SETTINGS, &dm0) || dm0.dmDisplayFrequency <= 1) continue;   // a virtual display without a rate
                ++asked;
                HWND w = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"p71", WS_POPUP, m.r.left + 10, m.r.top + 10, 64, 64, nullptr, nullptr, nullptr, nullptr);
                if (!w) continue;
                const Display q = QueryDisplay(w, VrrMode::Off, false);
                DEVMODEW dm = {}; dm.dmSize = sizeof(dm);
                const bool on = MonitorFromWindow(w, MONITOR_DEFAULTTONULL) == m.h;
                if (on && EnumDisplaySettingsW(m.dev.c_str(), ENUM_CURRENT_SETTINGS, &dm) && std::fabs(q.refreshHz - double(dm.dmDisplayFrequency)) < 1.0) ++same;
                seen += std::format(L"{}{:.3f} Hz lead {} us", seen.empty() ? L"" : L"; ", q.refreshHz, LeadUsFor(q.refreshHz));
                DestroyWindow(w);
            }
            if (!asked) wprintf(L"  (no display with a refresh rate here: the per-display lead is not checked)\n");
            else check(same == asked, L"Deliver lead: each display's own rate through a window placed on it", std::format(L"{} display(s): {}", asked, seen));
        }
        // P370/P374: the FG admission's held-on-time rule (default; PUSHMPC_TEST_HOLD_EXEMPT=0 = old rule): 8X 23.976 (threshold 2.6 ms), 240 Hz
        {
            const int64_t step = 417083, r240 = 41666; const uint32_t m8 = 8;
            check(HoldExemptFromEnv(nullptr) && HoldExemptFromEnv("") && HoldExemptFromEnv("1"), L"held-on-time rule: on by default (switch unset, empty or 1)");
            check(!HoldExemptFromEnv("0") && HoldExemptFromEnv("00") && HoldExemptFromEnv("0 "), L"held-on-time rule: PUSHMPC_TEST_HOLD_EXEMPT=0 (exactly) restores the old rule");
            {   // P376: the safety net (held share > 30 % for 12 windows on, 8 windows at or under 30 % off)
                HeldShareNet n; bool changed = false;
                for (int i = 0; i < 11; ++i) changed |= n.Window(60, 19);
                const bool notYet = !n.active && !changed;
                const bool on = n.Window(60, 19) && n.active;
                check(notYet && on, L"held-on-time safety net: on after 12 windows in a row over 30 % held (not after 11)");
                HeldShareNet b; for (int i = 0; i < 11; ++i) b.Window(60, 19);
                b.Window(60, 18); for (int i = 0; i < 11; ++i) b.Window(60, 19);
                const bool brokenRun = !b.active;
                HeldShareNet e; for (int i = 0; i < 30; ++i) e.Window(60, 18);
                HeldShareNet f; for (int i = 0; i < 30; ++i) f.Window(7, 7);
                check(brokenRun && !e.active && !f.active, L"held-on-time safety net: a broken run, exactly 30 % or under 8 delivered never turn it on");
                for (int i = 0; i < 7; ++i) n.Window(60, 10);
                const bool stillOn = n.active;
                n.Window(60, 40); for (int i = 0; i < 7; ++i) n.Window(60, 10);
                const bool reset = n.active;
                const bool off = n.Window(60, 10) && !n.active;
                check(stillOn && reset && off, L"held-on-time safety net: off after 8 windows in a row at or under 30 % (a high window starts the count over)");
                LogGate g; const bool a1 = g.Allow(0, 5000), a2 = g.Allow(1000, 5000), a3 = g.Allow(4999, 5000), a4 = g.Allow(5000, 5000);
                const uint32_t held1 = g.TakeHeld(), held2 = g.TakeHeld();
                check(a1 && !a2 && !a3 && a4 && held1 == 2 && held2 == 0, L"counterfactual log lines: at most one per 5 s, the held-back lines counted");
                // the old rule's would-be step-down from a shadow history (the counterfactual line's condition): two windows of
                // 60 delivered with 25 held on time and 0 late by the rule in use: the old rule is bad, the rule in use is not
                const AdmWin realH[2] = { { 60, 0 }, { 60, 0 } }, oldH[2] = { { 60, 25 }, { 60, 25 } };
                check(!AdmissionBad(realH, 2, 0, false) && AdmissionBad(oldH, 2, 0, false), L"held-on-time rule: the shadow old-rule history fires where the rule in use does not (would-be step-down)");
                check(DeliveryOverloaded(72, 1867) && !DeliveryOverloaded(5, 1804), L"held-on-time rule: the P298 r8-04 Auto cap window: the old count caps (72 of 1867), the new one does not (5 of 1804)");
            }
            check(!LateGenerated(10000, step, m8) && !AdmissionLateGenerated(0, 10000, step, m8, r240), L"held-on-time rule: on time, no hold: counted by neither rule");
            check(LateGenerated(5000 + r240, step, m8) && !AdmissionLateGenerated(5000, 5000 + r240, step, m8, r240), L"held-on-time rule: on time at the hand-over, held one refresh: old rule counts it, the new rule does not");
            check(AdmissionLateGenerated(5000, 5000 + 3 * r240, step, m8, r240), L"held-on-time rule: a 3-refresh stall still counts");
            check(AdmissionLateGenerated(30000, 40000, step, m8, r240), L"held-on-time rule: late at the hand-over still counts");
            check(AdmissionLateGenerated(5000, 5000 + r240, step, m8, 0) == LateGenerated(5000 + r240, step, m8), L"held-on-time rule: refresh not read yet -> the old rule");
            check(!AdmissionLateGenerated(0, r240 + r240 / 2, step, m8, r240) && AdmissionLateGenerated(0, r240 + r240 / 2 + 1, step, m8, r240), L"held-on-time rule: the hold limit is 1.5 refreshes (exclusive)");
            int bad = 0, n = 0;
            for (int64_t rf : { int64_t(0), r240, int64_t(69444), int64_t(166833) })
                for (int64_t s0 = -50000; s0 <= 50000; s0 += 1000)
                    for (int64_t h = 0; h <= 200000; h += 1000)
                        for (uint32_t mm : { 2u, 5u, 8u }) { ++n; if (AdmissionLateGenerated(s0, s0 + h, step, mm, rf) && !LateGenerated(s0 + h, step, mm)) ++bad; }
            check(bad == 0, L"held-on-time rule: never counts a frame the old rule does not", std::format(L"{} of {} combinations", bad, n));
        }
        // R4, the late rules per pair: the deliverer judges each output by its own pair's span (the submitted timestamps)
        {
            // the copier's / deliverer's view: the submitted source timestamps (m_sideByPts) and a sweep of lateness
            auto sweep = [&](const std::vector<int64_t>& src, uint32_t mult, int64_t median, int& gensOld, int& gensNew, int& realsOld, int& realsNew, int& differ, int64_t& maxBand, double lateFrac) {
                std::map<int64_t, int> sub; for (int64_t p : src) sub[p] = 0;
                gensOld = gensNew = realsOld = realsNew = differ = 0; maxBand = 0;
                for (size_t i = 0; i + 1 < src.size(); ++i) {
                    const int64_t a = src[i], span = src[i + 1] - src[i];
                    for (uint32_t k = 0; k < mult; ++k) {
                        const int64_t pts = a + span * k / mult;
                        const bool gen = k > 0;
                        const int64_t own = PairSpan100ns(sub, pts), step = own > 0 ? own : median;
                        // late by lateFrac of the frame's own slot (a generated frame: its output interval; a real one: its source interval)
                        const int64_t late = int64_t(lateFrac * double(gen ? span / mult : span));
                        const bool o = gen ? LateGenerated(late, median, mult) : LateReal(late, median);
                        const bool n = gen ? LateGenerated(late, step, mult) : LateReal(late, step);
                        (gen ? gensOld : realsOld) += o; (gen ? gensNew : realsNew) += n;
                        if (o != n) { ++differ; maxBand = std::max(maxBand, std::llabs(step - median) / (gen ? int64_t(mult) * 2 : 1)); }
                    }
                }
            };
            int go, gn, ro, rn, diff; int64_t band;
            // CFR 23.976 (exact 100 ns timestamps): the same decisions as the median, at every lateness from 0 to 1.5 slots
            std::vector<int64_t> cfr; for (int i = 0; i < 240; ++i) cfr.push_back(int64_t(i) * 10000000 * 1001 / 24000);
            const int64_t med24 = int64_t(41.708333 * 1e4);
            int cfrDiff = 0;
            int64_t cfrBand = 0;
            for (int f = 0; f <= 150; ++f) { sweep(cfr, 5, med24, go, gn, ro, rn, diff, band, f / 100.0); cfrDiff += diff; cfrBand = std::max(cfrBand, band); }
            check(cfrBand <= 1, L"late rule per pair: CFR 23.976 at 5x decides as the median did (151 lateness levels x 239 pairs), but at a tie within 100 ns", std::format(L"{} ties moved, by at most {} x 100 ns", cfrDiff, cfrBand));
            // the same with Matroska's 1 ms timestamps (41 / 42 ms steps): only frames within the rounding of the threshold differ
            std::vector<int64_t> mkv; for (int64_t p : cfr) mkv.push_back((p + 5000) / 10000 * 10000);
            int mkvDiff = 0; int64_t mkvBand = 0;
            for (int f = 0; f <= 150; ++f) { sweep(mkv, 5, med24, go, gn, ro, rn, diff, band, f / 100.0); mkvDiff += diff; mkvBand = std::max(mkvBand, band); }
            check(mkvBand <= 10000, L"late rule per pair: 1 ms timestamps move a threshold by at most the rounding (1 ms)", std::format(L"{} decisions moved, at most {:.2f} ms", mkvDiff, mkvBand / 1e4));
            // VFR: a 29.97-tagged file with 24p stretches (a 3:2 mix: 33.4 ms and 41.7 ms pairs, median 33.4), 4x. Every frame
            // late by 0.45 of its own slot is still in time: none may be dropped. The median rule drops the 41.7 ms pairs'.
            std::vector<int64_t> vfr; int64_t t = 0;
            for (int i = 0; i < 300; ++i) { vfr.push_back(t); t += (i % 5 < 3) ? 333667 : 417083; }
            const int64_t med30 = 333667;
            sweep(vfr, 4, med30, go, gn, ro, rn, diff, band, 0.45);
            check(gn == 0 && go > 0, L"late rule per pair: VFR 24/30 at 4x, every generated frame within half its own slot is kept (median rule: dropped)",
                  std::format(L"dropped {} (median rule {}) of {}", gn, go, 299 * 3));
            sweep(vfr, 4, med30, go, gn, ro, rn, diff, band, 1.1);
            const int longPairs = 299 - (299 * 3 + 4) / 5;
            check(rn == 299 && gn == 299 * 3, L"late rule per pair: VFR, a frame later than its own slot is still late (reals and generated)",
                  std::format(L"reals {} of 299, generated {} of {}", rn, gn, 299 * 3));
            sweep(vfr, 4, med30, go, gn, ro, rn, diff, band, 0.95);
            check(rn == 0 && ro >= longPairs - 1, L"late rule per pair: VFR, a real frame late by 0.95 of its own interval is kept (median rule drops the 41.7 ms ones)",
                  std::format(L"dropped {} (median rule {})", rn, ro));
            std::map<int64_t, int> sub{ { 0, 0 }, { 417083, 0 }, { 20000000, 0 } };
            check(PairSpan100ns(sub, 100000) == 417083 && PairSpan100ns(sub, 417083) == 0 && PairSpan100ns(sub, -5) == 0 && PairSpan100ns(sub, 30000000) == 0,
                  L"pair span: inside a pair its span; a gap over 1 s, before the first or after the last timestamp: not known (median)");
        }
        // P384 (TEST ONLY knob PUSHMPC_TEST_GRAIN_METER, grain_meter_capture.h): off unless exactly "1" (off = nothing created,
        // the ingress path unchanged); the tile layout of the offline reference (P359 tiles.json), the per-shot schedule, the checksum
        {
            namespace gm = pushmpc::grainmeter;
            wprintf(L"\n[P384: grain meter tile capture, TEST ONLY knob]\n");
            check(!gm::KnobOn(nullptr) && !gm::KnobOn("") && !gm::KnobOn("0") && !gm::KnobOn("true") && !gm::KnobOn("1 ") && !gm::KnobOn("11") && gm::KnobOn("1"),
                  L"grain meter knob: off when unset, empty, 0, true, \"1 \" or 11 (the path unchanged); on only for 1");
            const int ys[4] = { 14, 554, 1094, 1634 }, xs[4] = { 224, 1184, 2144, 3104 };
            bool lay = true; int x = 0, y = 0;
            for (int j = 0; j < 16; ++j) lay = lay && gm::TileOrigin(3840, 2160, j, x, y) && x == xs[j % 4] && y == ys[j / 4];
            check(lay, L"grain meter tiles: 3840x2160, the 16 tile corners of the offline reference (P359 tiles.json)");
            bool fit = true;
            for (int j = 0; j < 16; ++j) fit = fit && gm::TileOrigin(1920, 1080, j, x, y) && x >= 0 && y >= 0 && x + 512 <= 1920 && y + 512 <= 1080 && x % 2 == 0 && y % 2 == 0;
            check(fit && !gm::TileOrigin(720, 480, 0, x, y) && !gm::TileOrigin(3840, 2160, 16, x, y),
                  L"grain meter tiles: 1920x1080 tiles inside the picture and even; under 512 tall or tile 16: none");
            int caught = 0, trip[4] = {}, t = -1; bool order = true;
            for (uint64_t k = 0; k < 200; ++k) { const int s = gm::SlotOf(k, t); if (s >= 0) { ++caught; ++trip[t]; order = order && int(k) == gm::kCentre[t] - 1 + s; } }
            check(caught == 12 && trip[0] == 3 && trip[1] == 3 && trip[2] == 3 && trip[3] == 3 && order && gm::SlotOf(0, t) < 0 && t == -1 && gm::SlotOf(24, t) < 0,
                  L"grain meter schedule: 4 triplets per shot, frames 3-5, 9-11, 15-17, 21-23 after the shot start, nothing else", std::format(L"{} frames", caught));
            const uint8_t a = 'a', ab[2] = { 'a', 'b' };
            check(gm::Fnv1a(&a, 1) == 0xe40c292cu && gm::Fnv1a(ab + 1, 1, gm::Fnv1a(ab, 1)) == gm::Fnv1a(ab, 2),
                  L"grain meter checksum: FNV-1a 32 known answer (\"a\"), row by row = in one go");
        }
        // P386 (TEST ONLY, grain_meter.h): the shot clock restarts at 1 after a reset (open / close); the back end's own self-test;
        // the worker on the reference tiles (P359 dump: PUSHMPC_TEST_GRAIN_TILES = its tiles-u16.raw) reproduces the reference tool's
        // per-band table (grain_meter_ref.cpp --front + back end, rule G3: P365 out-G3.txt): states exact, sigma and levels within 1e-6
        {
            namespace gm = pushmpc::grainmeter;
            wprintf(L"\n[P386: grain meter maths on its worker thread, TEST ONLY knob]\n");
            gm::ShotClock c; bool n1 = false, n2 = false, n3 = false;
            const uint64_t k0 = c.Next(false, 0, &n1), k1 = c.Next(false, 0, &n2); const uint64_t s1 = c.shot; c.Next(false, 1, &n3); const uint64_t s2 = c.shot;
            c.Reset(); bool n4 = false; const uint64_t k4 = c.Next(false, 7, &n4);
            check(k0 == 0 && n1 && k1 == 1 && !n2 && s1 == 1 && n3 && s2 == 2 && n4 && k4 == 0 && c.shot == 1,
                  L"grain meter shot clock: first frame = shot 1, a new cut count = next shot, after a reset (open / close) shot 1 again");
            {   // P530 (TEST ONLY): the cut dedupe feeding the shot clock (guard count + merge flag count); shots over 60 submits; a cut seen by one source = one shot
                struct Ev { int at; int src; };   // src 0 = guard, 1 = merge flag
                auto shots = [](std::initializer_list<Ev> ev, uint64_t& ab) {
                    gm::CutDedupe d; gm::ShotClock c; uint64_t g = 0, m = 0; ab = 0;
                    for (int t = 0; t < 60; ++t) { for (const Ev& e : ev) if (e.at == t) (e.src ? m : g) += 1; c.Next(false, d.Next(g, m, false)); }
                    ab = d.absorbed; return c.shot; };
                uint64_t a[7] = {};
                const uint64_t sG = shots({{10, 0}}, a[0]), sM = shots({{10, 1}}, a[1]), sMG = shots({{10, 1}, {13, 0}}, a[2]), sGM = shots({{10, 0}, {15, 1}}, a[3]),
                               sSame = shots({{10, 0}, {10, 1}}, a[4]), sTwo = shots({{10, 0}, {13, 1}, {30, 1}, {33, 0}}, a[5]), sFar = shots({{10, 0}, {19, 1}}, a[6]);
                check(sG == 2 && a[0] == 0 && sM == 2 && a[1] == 0 && sMG == 2 && a[2] == 1 && sGM == 2 && a[3] == 1 && sSame == 2 && a[4] == 1 && sTwo == 3 && a[5] == 2 && sFar == 3 && a[6] == 0,
                      L"P530 cut dedupe: guard alone / merge alone = 1 cut; merge then guard +3, guard then merge +5, same submit = 1 cut (1 absorbed); two cuts 20 apart, each seen by both = 2 cuts; guard then merge +9 (outside 8) = 2 cuts",
                      std::format(L"shots {} {} {} {} {} {} {} absorbed {} {} {} {} {} {} {}", sG, sM, sMG, sGM, sSame, sTwo, sFar, a[0], a[1], a[2], a[3], a[4], a[5], a[6]));
            }
            check(gm::ref::selftest() == 0, L"grain meter back end: the reference's 5 synthetic cases (level, sparse, tie, gates, clean)");
            {   // P510: the TEST ONLY knob PUSHMPC_TEST_GRAIN_METER_THREADS: unset / 0 / garbage / negative = 1, a number = itself, capped at 16; unset afterwards
                const char* had = std::getenv("PUSHMPC_TEST_GRAIN_METER_THREADS"); const std::string keep = had ? had : "";
                auto knob = [](const char* v) { _putenv_s("PUSHMPC_TEST_GRAIN_METER_THREADS", v ? v : ""); return gm::Worker::ThreadsKnob(); };
                const int kUnset = knob(nullptr), k0 = knob("0"), kG = knob("abc"), kN = knob("-3"), k4 = knob("4"), k16 = knob("16"), k99 = knob("99");
                _putenv_s("PUSHMPC_TEST_GRAIN_METER_THREADS", keep.c_str());
                check(kUnset == 1 && k0 == 1 && kG == 1 && kN == 1 && k4 == 4 && k16 == 16 && k99 == 16,
                      L"P510 grain meter threads knob: unset / 0 / abc / -3 -> 1, 4 -> 4, 16 -> 16, 99 -> 16 (cap)",
                      std::format(L"{} {} {} {} {} {} {}", kUnset, k0, kG, kN, k4, k16, k99));
            }
            const char* tp = std::getenv("PUSHMPC_TEST_GRAIN_TILES");
            std::vector<uint8_t> raw;
            if (tp) { std::ifstream f(tp, std::ios::binary); raw.resize(size_t(12) * 16 * 512 * 512 * 2); if (!f.read(reinterpret_cast<char*>(raw.data()), std::streamsize(raw.size()))) raw.clear(); }
            if (!tp) wprintf(L"  grain meter worker: NOT RUN (set PUSHMPC_TEST_GRAIN_TILES to the reference tiles-u16.raw to run it)\n");
            else if (raw.empty()) check(false, L"grain meter worker: reference tiles (PUSHMPC_TEST_GRAIN_TILES) not readable");
            else {
                std::vector<std::string> lines; std::mutex lm;
                std::vector<std::pair<uint64_t, gm::ref::Result>> res; int accepted = 0;
                bool lv0 = true, lv1 = false, lv2 = true, lv00 = true; double sdPre[6], sdOne[6], sdTwo[6], sdZero[6];
                std::vector<gm::Worker::EarlyTable> early1; std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> blk1; double wall1 = 0;   // P506
                {
                    // identity arm: a tile against itself: seeds 0, every flat block's pb and fm exactly 0
                    gm::ref::fe::Img G{512, 512, std::vector<float>(size_t(512) * 512)};
                    for (size_t i = 0; i < G.v.size(); ++i) G.v[i] = float(uint16_t(raw[2 * i] | (raw[2 * i + 1] << 8)));
                    const gm::ref::fe::Unit u = gm::ref::fe::frontUnit(G, G, G, false);
                    bool id = !u.fb.empty() && u.seed[0][0] == 0 && u.seed[0][1] == 0 && u.seed[1][0] == 0 && u.seed[1][1] == 0;
                    for (size_t i = 0; i < u.fb.size(); ++i) id = id && u.pb[i] == 0.0 && u.fm[i] == 0.0f;
                    check(id, L"grain meter front end identity: a reference tile against itself: seeds 0, pb and fm exactly 0", std::format(L"{} flat blocks", u.fb.size()));
                }
                {
                    gm::Worker w([&](const std::string& l) { std::lock_guard g(lm); lines.push_back(l); }, {}, 1);   // P506: 1 tile thread (today's path)
                    w.KeepBlocks(); const auto t0 = std::chrono::steady_clock::now();
                    lv0 = w.Levels(1, sdPre);   // P499 G2: before any table: false, all 0
                    std::vector<uint8_t> st(size_t(2048) * 2 * 6144);   // the capture's stacked layout: 3 slots of 4 x 4 tiles, u16
                    for (int t = 0; t < 4; ++t) {
                        for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) for (int y = 0; y < 512; ++y)
                            memcpy(st.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + y) * 4096 + size_t(j % 4) * 1024,
                                   raw.data() + ((size_t(3 * t + s) * 16 + j) * 512 + y) * 1024, 1024);
                        accepted += w.Submit(1, t, st.data(), 4096, gm::Sample::U16Codes, nullptr);   // back to back: a shot's 4 triplets fit the queue
                    }
                    w.Drain(); res = w.Results(); early1 = w.Early(); blk1 = w.ShotBlocks();
                    wall1 = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    lv1 = w.Levels(1, sdOne); lv2 = w.Levels(2, sdTwo); lv00 = w.Levels(0, sdZero);   // P499 G3 / G2
                }
                // P576 merge: rel/1.0's P444 row kept: one shot of the 4 reference triplets through a Worker on `threads` threads; returns the threads used
                auto runWorker = [&](int threads, std::vector<std::string>& out, std::vector<std::pair<uint64_t, gm::ref::Result>>& rs, int& acc) {
                    gm::Worker w([&](const std::string& l) { std::lock_guard g(lm); out.push_back(l); }, {}, threads);
                    std::vector<uint8_t> st(size_t(2048) * 2 * 6144);
                    for (int t = 0; t < 4; ++t) {
                        for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) for (int y = 0; y < 512; ++y)
                            memcpy(st.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + y) * 4096 + size_t(j % 4) * 1024,
                                   raw.data() + ((size_t(3 * t + s) * 16 + j) * 512 + y) * 1024, 1024);
                        acc += w.Submit(1, t, st.data(), 4096, gm::Sample::U16Codes, nullptr);
                    }
                    w.Drain(); rs = w.Results();
                    return w.Threads();
                };
                const int nDefault = gm::Worker::ThreadsKnob();   // grain/merge P506: the default tile threads = the TEST ONLY knob (1 when unset)
                // P444: the tiles of a triplet on 1 vs 4 threads: the shot's table (every band field, clip, limits) the same bytes
                {
                    auto bytes = [](const std::vector<std::pair<uint64_t, gm::ref::Result>>& rs) {
                        std::string b; auto put = [&](const void* p, size_t n) { b.append(static_cast<const char*>(p), n); };
                        for (auto& [shot, r] : rs) {
                            put(&shot, sizeof shot);
                            for (const gm::ref::Band& e : r.b) {
                                put(&e.n, sizeof e.n); put(&e.nTrip, sizeof e.nTrip); put(&e.nTiles5, sizeof e.nTiles5); put(&e.decidable, sizeof e.decidable);
                                for (double d : { e.sigma, e.ciLo, e.ciHi, e.level, e.levelOut, e.nanShare }) put(&d, sizeof d);
                                b += e.state + '\0' + e.stateOut + '\0';
                            }
                            b += r.clip + '\0'; for (int v : { r.gated, r.ruleDrops, r.clippedLo, r.clippedHi }) put(&v, sizeof v);
                        }
                        return b;
                    };
                    std::vector<std::string> l1, l4; std::vector<std::pair<uint64_t, gm::ref::Result>> r1, r4; int a1 = 0, a4 = 0;
                    const int n1 = runWorker(1, l1, r1, a1), n4 = runWorker(4, l4, r4, a4);
                    const std::string b1 = bytes(r1), b4 = bytes(r4);
                    check(n1 == 1 && n4 == 4 && a1 == 4 && a4 == 4 && r1.size() == 1 && r4.size() == 1 && b1 == b4 && gm::FormatResult(r1[0].second) == gm::FormatResult(r4[0].second),
                          L"grain meter worker threads: a triplet's tiles on 1 vs 4 threads give the same table bytes (every band field, clip, limits)",
                          std::format(L"threads {} vs {}, {} vs {} table(s), {} vs {} bytes, identical {}; default here {} thread(s)", n1, n4, r1.size(), r4.size(), b1.size(), b4.size(), b1 == b4 ? 1 : 0, nDefault));
                }
                struct Want { int n, nt, n5, dec; double sigma; const char* st; const char* so; double lv; };
                const Want want[6] = { { 60, 4, 5, 1, 9.1601672389, "grain", "grain", 9.1601672389 }, { 785, 4, 9, 1, 9.2526340394, "grain", "grain", 9.2526340394 },
                                       { 178, 4, 9, 1, 9.3143495813, "grain", "grain", 9.3143495813 }, { 17, 4, 2, 0, 8.7772254192, "", "grain(from 320-448)", 9.3143495813 },
                                       { 0, 0, 0, 0, NAN, "", "grain(from 320-448)", 9.3143495813 }, { 0, 0, 0, 0, NAN, "", "grain(from 320-448)", 9.3143495813 } };
                bool st = res.size() == 1 && res[0].first == 1; double dl = 0, ds = 0;
                if (st) {
                    const gm::ref::Result& r = res[0].second;
                    st = r.clip == "grain" && r.gated == 1364 && r.ruleDrops == 324 && r.clippedLo == 0 && r.clippedHi == 0;
                    for (int m = 0; m < 6; ++m) {
                        const gm::ref::Band& e = r.b[m]; const Want& q = want[m];
                        st = st && e.n == q.n && e.nTrip == q.nt && e.nTiles5 == q.n5 && int(e.decidable) == q.dec && e.state == q.st && e.stateOut == q.so && (std::isnan(q.sigma) == std::isnan(e.sigma));
                        dl = std::max(dl, std::fabs(e.levelOut - q.lv)); if (!std::isnan(q.sigma)) ds = std::max(ds, std::fabs(e.sigma - q.sigma));
                    }
                }
                int tables = 0, sums = 0; for (auto& l : lines) { tables += l.find(" measured (") != std::string::npos; sums += l.find("taken by the worker") != std::string::npos; }
                // P432: the worker runs the fast front end (fp32 SIMD search + dedupe); ruling 12-05 17:40: counts, states, clip exact, levels <= 0.01
                check(accepted == 4 && st && dl <= 0.01 && ds <= 0.01 && tables == 1 && sums == 4,
                      std::format(L"grain meter worker ({}): reference tiles -> the tool's per-band table (n, states, clip, limits exact; sigma, level within 0.01)", [] { const std::string n = gm::ref::fe::FastPathName(); return std::wstring(n.begin(), n.end()); }()),
                      std::format(L"{} of 4 accepted, level diff {:.3g}, sigma diff {:.3g}, {} table line(s), {} checksum line(s)", accepted, dl, ds, tables, sums));
                for (auto& l : lines) if (l.find(" measured (") != std::string::npos) printf("  %s\n", l.c_str());
                // P432 block bars, fast vs verbatim per unit (pb, ge rel 1e-4; fm abs 1e-4; flat lists and lvl exact). A unit's misses are accepted
                // only when its first diverging search differs at float-level cost ties alone (verbatim best vs second-best rel gap <= 1e-6)
                {
                    auto tileOf = [&](int sl, int j) { gm::ref::fe::Img im{512, 512, std::vector<float>(size_t(512) * 512)};
                        const uint8_t* p = raw.data() + (size_t(sl) * 16 + j) * 512 * 512 * 2; for (size_t i = 0; i < im.v.size(); ++i) im.v[i] = float(uint16_t(p[2 * i] | (p[2 * i + 1] << 8))); return im; };
                    int miss = 0, missTie = 0, badUnits = 0, flipUnits = 0, blocks = 0; double mpb = 0, mge = 0, mfm = 0;
                    for (int u = 0; u < 64; ++u) {
                        const int t = u / 16, j = u % 16; const auto G = tileOf(3 * t + 1, j), A = tileOf(3 * t, j), B = tileOf(3 * t + 2, j);
                        std::vector<gm::ref::fe::Rec> rv, rf;
                        const auto V = gm::ref::fe::frontUnit(G, A, B, false, 1, &rv), F = gm::ref::fe::frontUnit(G, A, B, false, 2, &rf);
                        int um = V.fb != F.fb ? 1 : 0;
                        for (size_t i = 0; V.fb == F.fb && i < V.fb.size(); ++i) { ++blocks;
                            const double rp = std::fabs(F.pb[i] - V.pb[i]) / std::max(std::fabs(V.pb[i]), 1e-300), rg = std::fabs(F.ge[i] - V.ge[i]) / std::max(std::fabs(V.ge[i]), 1e-300),
                                         af = std::fabs(double(F.fm[i]) - double(V.fm[i]));
                            mpb = std::max(mpb, rp); mge = std::max(mge, rg); mfm = std::max(mfm, af);
                            um += rp > 1e-4 || rg > 1e-4 || af > 1e-4 || F.lvl[i] != V.lvl[i]; }
                        // tie attribution: the first search whose argmins differ; every differing tile there must be a tie in the verbatim costs
                        bool tie = true; int first = -1;
                        for (size_t q = 0; q < std::min(rv.size(), rf.size()) && first < 0; ++q)
                            for (size_t k = 0; k < rv[q].k.size(); ++k) if (rv[q].k[k] != rf[q].k[k]) { first = int(q);
                                const double gap = (double(rv[q].sc[k]) - double(rv[q].bc[k])) / std::max(std::fabs(double(rv[q].bc[k])), 1e-300); tie = tie && gap <= 1e-6;
                                printf("  grain meter tie flip: unit %d search %d tile %zu (ty %zu tx %zu): verbatim k %d best %.9g 2nd %.9g (rel gap %.3g) | fast k %d -> %s\n", u, int(q), k,
                                       k / rv[q].nx, k % rv[q].nx, rv[q].k[k], rv[q].bc[k], rv[q].sc[k], gap, rf[q].k[k], gap <= 1e-6 ? "TIE" : "NOT A TIE"); }
                        flipUnits += first >= 0;
                        if (um) { miss += um; if (first >= 0 && tie) missTie += um; else ++badUnits;
                            printf("  grain meter block-bar miss: unit %d, %d block(s)%s -> %s\n", u, um, V.fb != F.fb ? " (flat list differs)" : "", first >= 0 && tie ? "accepted (tie flip)" : "FAIL (no tie)"); }
                    }
                    check(badUnits == 0, L"grain meter fast front end vs verbatim, 64 reference units: block bars met, or missed only after float cost ties (ruling 12-05)",
                          std::format(L"{} blocks, max pb rel {:.3g} ge rel {:.3g} fm abs {:.3g}; {} miss(es), {} from tie flips; {} unit(s) with argmin flips; {} unit(s) failing",
                                      blocks, mpb, mge, mfm, miss, missTie, flipUnits, badUnits));
                }
                // P499 (2b-2): the merge strength hand-off
                bool z = !lv0 && !lv2 && !lv00;
                for (int b = 0; b < 6; ++b) z = z && sdPre[b] == 0.0 && sdTwo[b] == 0.0 && sdZero[b] == 0.0;
                check(z, L"P499 G2 merge levels: before the shot's table, for another shot (2) and shot 0: none, all 6 = 0 (merge off)");
                bool eq = lv1 && res.size() == 1; double dw = 0;
                for (int b = 0; eq && b < 6; ++b) { eq = sdOne[b] == res[0].second.b[b].levelOut; dw = std::max(dw, std::fabs(sdOne[b] - want[b].lv)); }
                check(eq && dw <= (gm::ref::fe::VerbatimSearch() ? 1e-6 : 0.01), L"P499 G3 merge levels: after the reference shot = its per-band levelOut bit for bit (one frame-wide vector)",
                      std::format(L"{:.6f} {:.6f} {:.6f} {:.6f} {:.6f} {:.6f}, max diff to the table {:.3g}", sdOne[0], sdOne[1], sdOne[2], sdOne[3], sdOne[4], sdOne[5], dw));
                gm::ref::Result ab = res.empty() ? gm::ref::Result{} : res[0].second; ab.clip = "abstain"; double sa[6], sb[6], sc[6]; const double lvx[6] = {1, 2, 3, 4, 5, 6};
                const bool pa = gm::Worker::Publishable(ab, sa), pb = res.empty() ? false : gm::Worker::Publishable(res[0].second, sb);
                const bool la = gm::Worker::LevelsOf(1, nullptr, 1, sc);
                bool g4 = !pa && pb && !la; for (int b = 0; b < 6; ++b) g4 = g4 && sa[b] == 0.0 && sc[b] == 0.0;
                check(g4 && gm::Worker::LevelsOf(3, lvx, 3, sc) && sc[5] == 6.0, L"P499 G4 merge levels: a clip that abstained publishes none (all 0); a grain clip publishes");
                const pushmpc::grainmerge::Consts c0 = pushmpc::grainmerge::MakeConsts(sdZero, 64, 64);
                bool g1 = true; for (int b = 0; b < 6; ++b) g1 = g1 && c0.s2[b][3] == 0.0f && c0.s2[b][0] == 0.0f;
                check(g1, L"P499 G1 merge levels 0: every band's constant sD (.w) is 0 -> the merge pass takes its exact passthrough branch (GmV2: s.w == 0 -> Out = Gt)");
                {   // P551: the merge strength = kGrainMergeStrengthScale (0.5) x the meter level on the WHOLE sD, bit for bit (power-of-two scale); a TEST sD (asIs) unchanged
                    namespace gq = pushmpc::grainmerge; const double lvF[6] = {1, 2.5, 3.25, 9.3143495813, 0.75, 6}; double sh[6], sp[6];
                    gq::MergeStrength(lvF, false, sh); gq::MergeStrength(lvF, true, sp);
                    const gq::Consts cl = gq::MakeConsts(lvF, 64, 64), ch = gq::MakeConsts(sh, 64, 64), cp = gq::MakeConsts(sp, 64, 64);
                    bool g6 = gq::kGrainMergeStrengthScale == 0.5 && std::memcmp(cp.s2, cl.s2, sizeof cl.s2) == 0;
                    for (int b = 0; b < 6; ++b) g6 = g6 && ch.s2[b][3] == 0.5f * cl.s2[b][3] && ch.s2[b][2] == 0.5f * cl.s2[b][2] && ch.s2[b][0] == 0.25f * cl.s2[b][0] && ch.s2[b][1] == 0.25f * cl.s2[b][1] && ch.s2[b][3] > 0.0f;
                    check(g6, L"P551 merge strength: 0.5 x level on all four constants (sD, 3 sD exactly half; sD^2, sD^2/2 exactly a quarter); a TEST sD as is",
                          std::format(L"band 3 level {:.9g} -> sD {:.9g}, 3 sD {:.9g}", cl.s2[3][3], ch.s2[3][3], ch.s2[3][2]));
                }
                // P506: the worker on 4 tile threads (blocks appended in (t, j) order) + early publish once rule A decides (3 triplets)
                {
                    auto bitsD = [](double a, double b) { return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b); };
                    auto sameRes = [&](const gm::ref::Result& a, const gm::ref::Result& b) {
                        bool e = a.clip == b.clip && a.gated == b.gated && a.ruleDrops == b.ruleDrops && a.clippedLo == b.clippedLo && a.clippedHi == b.clippedHi;
                        for (int m = 0; m < 6; ++m) { const gm::ref::Band& x = a.b[m]; const gm::ref::Band& y = b.b[m];
                            e = e && x.n == y.n && x.nTrip == y.nTrip && x.nTiles5 == y.nTiles5 && x.decidable == y.decidable && bitsD(x.sigma, y.sigma) && bitsD(x.ciLo, y.ciLo)
                                  && bitsD(x.ciHi, y.ciHi) && bitsD(x.level, y.level) && bitsD(x.levelOut, y.levelOut) && bitsD(x.nanShare, y.nanShare) && x.state == y.state && x.stateOut == y.stateOut; }
                        return e; };
                    std::vector<std::string> l4; std::mutex m4; std::vector<std::pair<uint64_t, gm::ref::Result>> res4; std::vector<gm::Worker::EarlyTable> early4;
                    std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> blk4; bool lvE = false, resEmptyAtEarly = false, idle = false; double sdE[6] = {}; int acc4 = 0, thr4 = 0;
                    const auto t0 = std::chrono::steady_clock::now(); double wall4 = 0;
                    {
                        gm::Worker w([&](const std::string& l) { std::lock_guard g(m4); l4.push_back(l); }, {}, 4); thr4 = w.Threads(); w.KeepBlocks();
                        std::vector<uint8_t> st(size_t(2048) * 2 * 6144);
                        for (int t = 0; t < 4; ++t) {
                            for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) for (int y = 0; y < 512; ++y)
                                memcpy(st.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + y) * 4096 + size_t(j % 4) * 1024,
                                       raw.data() + ((size_t(3 * t + s) * 16 + j) * 512 + y) * 1024, 1024);
                            acc4 += w.Submit(1, t, st.data(), 4096, gm::Sample::U16Codes, nullptr);
                            if (t == 2) { idle = w.WaitIdleFor(std::chrono::milliseconds(600000)); lvE = w.Levels(1, sdE); resEmptyAtEarly = w.Results().empty(); }
                        }
                        w.Drain(); res4 = w.Results(); early4 = w.Early(); blk4 = w.ShotBlocks();
                        wall4 = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    }
                    // (a) block lists bit for bit, field by field
                    bool bb = blk1.size() == 1 && blk4.size() == 1 && blk1[0].second.size() == blk4[0].second.size() && !blk1[0].second.empty(); size_t nb = bb ? blk1[0].second.size() : 0;
                    for (size_t i = 0; bb && i < nb; ++i) { const gm::ref::Block& x = blk1[0].second[i]; const gm::ref::Block& y = blk4[0].second[i];
                        bb = bitsD(x.pb, y.pb) && std::bit_cast<uint32_t>(x.fm) == std::bit_cast<uint32_t>(y.fm) && bitsD(x.ge, y.ge) && bitsD(x.lvl, y.lvl) && x.t == y.t && x.j == y.j; }
                    const bool fin = res.size() == 1 && res4.size() == 1 && sameRes(res[0].second, res4[0].second);
                    check(thr4 == 4 && acc4 == 4 && bb && fin, L"P506 grain meter worker 4 tile threads == 1 thread: every flat block and the final table bit for bit",
                          std::format(L"{} threads, {} of 4 accepted, {} blocks, wall 1 thread {:.1f} s, 4 threads {:.1f} s (shared PC, indicative)", thr4, acc4, nb, wall1, wall4));
                    // (b) early table (3 triplets) == meter(blocks of triplets 0-2), from the 1-thread run's blocks (a prefix in (t, j) order)
                    std::vector<gm::ref::Block> pre; bool prefix = true; if (!blk1.empty()) for (const auto& b : blk1[0].second) { if (b.t != 22) { prefix = prefix && pre.size() == size_t(&b - blk1[0].second.data()); pre.push_back(b); } }
                    const gm::ref::Result ref3 = gm::ref::meter(pre, gm::kKhp, true); double sdR[6]; const bool pubR = gm::Worker::Publishable(ref3, sdR);
                    bool lvEq = lvE == pubR; for (int b = 0; b < 6; ++b) lvEq = lvEq && bitsD(sdE[b], sdR[b]);
                    const bool e1 = early1.size() == 1 && early1[0].shot == 1 && early1[0].trips == 3 && sameRes(early1[0].res, ref3);
                    const bool e4 = early4.size() == 1 && early4[0].shot == 1 && early4[0].trips == 3 && sameRes(early4[0].res, ref3);
                    check(prefix && e1 && e4 && idle && resEmptyAtEarly && lvE && lvEq, L"P506 early publish after triplet 3: table == meter(blocks of triplets 0-2) bit for bit (1 and 4 threads); its levels are published before the shot closes",
                          std::format(L"clip {}, levels {:.6f} {:.6f} {:.6f} {:.6f} {:.6f} {:.6f}, {} blocks of 3 triplets", std::wstring(ref3.clip.begin(), ref3.clip.end()), sdE[0], sdE[1], sdE[2], sdE[3], sdE[4], sdE[5], pre.size()));
                    // (c) negative control: the comparator tells the 3-triplet table from the final one
                    check(!res.empty() && !sameRes(ref3, res[0].second), L"P506 negative control: the early (3-triplet) table differs from the final (4-triplet) one under the same comparator");
                    int tab4 = 0; for (auto& l : l4) tab4 += l.find(" measured (") != std::string::npos;
                    check(tab4 == 1, L"P506 4-thread run: one table line per shot (the early line is separate)");
                    for (auto* v : {&lines, &l4}) for (auto& l : *v) if (l.find("early levels (") != std::string::npos || l.find("worker time since") != std::string::npos) printf("  %.400s\n", l.c_str());
                    // P522: a shot change with flows pending and a refused Submit with flows (worker level; the one-shot harness clip cannot reach them).
                    // Flows = the CPU's own phasecorr + align (frontUnit's seed, gap, fl) on tiles 0 and 5; the rest run the CPU path. The worker's onStart
                    // waits on a latch until all 5 Submits returned, so the queue is full (4 waiting) at the 5th by construction, not by timing.
                    {
                        auto tileImg = [&](int t, int s, int j) { gm::ref::fe::Img im{512, 512, std::vector<float>(size_t(512) * 512)};
                            const uint8_t* p = raw.data() + (size_t(3 * t + s) * 16 + size_t(j)) * 512 * 1024;
                            for (size_t i = 0; i < im.v.size(); ++i) im.v[i] = float(uint16_t(p[2 * i] | (p[2 * i + 1] << 8)));
                            return im; };
                        auto stackT = [&](int t, std::vector<uint8_t>& st) { st.assign(size_t(2048) * 2 * 6144, 0);
                            for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) for (int y = 0; y < 512; ++y)
                                memcpy(st.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + y) * 4096 + size_t(j % 4) * 1024, raw.data() + ((size_t(3 * t + s) * 16 + j) * 512 + y) * 1024, 1024); };
                        const int kOk[2] = { 0, 5 };
                        gm::TileFlows cf[4][2];
                        for (int h = 0; h < 2; ++h) {   // 4 frontUnit calls at a time
                            std::vector<std::thread> th;
                            for (int t = 2 * h; t < 2 * h + 2; ++t) for (int q = 0; q < 2; ++q) th.emplace_back([&, t, q] {
                                const int j = kOk[q]; const gm::ref::fe::Unit u = gm::ref::fe::frontUnit(tileImg(t, 1, j), tileImg(t, 0, j), tileImg(t, 2, j), false);
                                gm::TileFlows& f = cf[t][q]; f.ok = true;
                                for (int k = 0; k < 2; ++k) { f.seed[k][0] = u.seed[k][0]; f.seed[k][1] = u.seed[k][1]; f.gap[k] = u.pcgap[k]; f.fl[k][0] = u.fl[k][0]; f.fl[k][1] = u.fl[k][1]; } });
                            for (auto& x : th) x.join();
                        }
                        auto mk = [&](int t, int zeroTile) {   // a fresh TripFlows per Submit (the worker moves the flows out); zeroTile >= 0: only that tile, flows all 0, seeds kept
                            auto p = std::make_shared<gm::TripFlows>(16);
                            for (int q = 0; q < 2; ++q) { const int j = kOk[q]; if (zeroTile >= 0 && j != zeroTile) continue; (*p)[size_t(j)] = cf[t][q];
                                if (j == zeroTile) for (auto& a : (*p)[size_t(j)].fl) for (auto& b : a) std::fill(b.begin(), b.end(), 0.0f); }
                            return p; };
                        auto sameBlk = [&](const gm::ref::Block& x, const gm::ref::Block& y) { return bitsD(x.pb, y.pb) && std::bit_cast<uint32_t>(x.fm) == std::bit_cast<uint32_t>(y.fm)
                            && bitsD(x.ge, y.ge) && bitsD(x.lvl, y.lvl) && x.t == y.t && x.j == y.j; };
                        auto sameList = [&](const std::vector<gm::ref::Block>& a, const std::vector<gm::ref::Block>& b) {
                            if (a.size() != b.size()) return false; for (size_t i = 0; i < a.size(); ++i) if (!sameBlk(a[i], b[i])) return false; return true; };
                        auto ofTile = [](const std::vector<gm::ref::Block>& v, int j) { std::vector<gm::ref::Block> o; for (const auto& b : v) if (b.j == j) o.push_back(b); return o; };
                        std::vector<gm::ref::Block> pre0; bool pfx0 = !blk1.empty();
                        if (pfx0) for (const auto& b : blk1[0].second) if (b.t == 4) { pfx0 = pfx0 && pre0.size() == size_t(&b - blk1[0].second.data()); pre0.push_back(b); }
                        const gm::ref::Result ref1 = gm::ref::meter(pre0, gm::kKhp, true);
                        std::vector<std::string> l5; std::mutex m5; std::atomic<bool> go{false};
                        std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> blk5; std::vector<std::pair<uint64_t, gm::ref::Result>> res5;
                        std::vector<std::shared_ptr<gm::TripFlows>> fa; long useRef = -1; bool useAcc = true; int acc5 = 0, ref5 = 0, refAt = -1;
                        {
                            gm::Worker w([&](const std::string& l) { std::lock_guard g(m5); l5.push_back(l); }, [&] { go.wait(false); }, 4); w.KeepBlocks();
                            std::vector<uint8_t> st; const auto ts = std::chrono::steady_clock::now();
                            const int sub[5][2] = { { 1, 0 }, { 2, 0 }, { 2, 1 }, { 2, 2 }, { 2, 3 } };
                            for (int i = 0; i < 5; ++i) {
                                stackT(sub[i][1], st); auto f = mk(sub[i][1], -1);
                                if (w.Submit(uint64_t(sub[i][0]), sub[i][1], st.data(), 4096, gm::Sample::U16Codes, nullptr, f, ts)) { ++acc5; fa.push_back(f); }
                                else { ++ref5; refAt = i; useRef = f.use_count(); }
                            }
                            go.store(true); go.notify_all();
                            w.Drain(); blk5 = w.ShotBlocks(); res5 = w.Results();
                            for (auto& f : fa) useAcc = useAcc && f.use_count() == 1;
                        }
                        auto has = [&](const char* a, const char* b) { int n = 0; for (auto& l : l5) n += l.find(a) != std::string::npos && (!b || l.find(b) != std::string::npos); return n; };
                        const int m1 = has("shot 1 measured (1 triplet(s)", nullptr), m2 = has("shot 2 measured (3 triplet(s)", nullptr),
                                  f1 = has("shot 1 final table (1 triplet(s))", "tiles on GPU flows 2 CPU 14;"), f2 = has("shot 2 final table (3 triplet(s))", "tiles on GPU flows 6 CPU 42;"),
                                  dropped = has("dropped at close", nullptr);
                        const bool b1 = blk5.size() == 2 && blk5[0].first == 1 && !pre0.empty() && pfx0 && sameList(blk5[0].second, pre0);
                        const bool b2 = blk5.size() == 2 && blk5[1].first == 2 && !pre.empty() && sameList(blk5[1].second, pre);
                        const bool r12 = res5.size() == 2 && res5[0].first == 1 && res5[1].first == 2 && sameRes(res5[0].second, ref1) && sameRes(res5[1].second, ref3);
                        check(acc5 == 4 && b1 && b2 && r12 && m1 == 1 && m2 == 1 && f1 == 1 && f2 == 1 && dropped == 0,
                              L"P522 grain meter worker, shot change with flows pending (4 threads, tiles 0 and 5 on outside flows): shot 1 (triplet 0) and shot 2 (triplets 0-2) blocks and tables == the 1-thread run's prefixes bit for bit",
                              std::format(L"{} of 5 accepted, shot 1 {} blocks (ref {}), shot 2 {} blocks (ref {}), tables {} ({}), lines measured {} {} final {} {}, dropped {}", acc5,
                                          blk5.size() > 0 ? blk5[0].second.size() : 0, pre0.size(), blk5.size() > 1 ? blk5[1].second.size() : 0, pre.size(), res5.size(), int(r12), m1, m2, f1, f2, dropped));
                        check(ref5 == 1 && refAt == 4 && useRef == 1 && useAcc && fa.size() == 4,
                              L"P522 grain meter worker: the 5th Submit with flows while 4 triplets wait is refused (false) and keeps no reference to its flows; every accepted triplet's flows are released after Drain",
                              std::format(L"refused {} (at Submit {}), refused flows use_count {}, accepted flows all released {}", ref5, refAt + 1, useRef, int(useAcc)));
                        std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> blkN; int accN = 0;
                        {
                            gm::Worker w([](const std::string&) {}, {}, 4); w.KeepBlocks(); std::vector<uint8_t> st; stackT(0, st);
                            accN = w.Submit(1, 0, st.data(), 4096, gm::Sample::U16Codes, nullptr, mk(0, 0)); w.Drain(); blkN = w.ShotBlocks();
                        }
                        bool d0 = false, eqRest = blkN.size() == 1; size_t n0 = 0, r0 = ofTile(pre0, 0).size();
                        if (eqRest) { const auto t0b = ofTile(blkN[0].second, 0); n0 = t0b.size(); d0 = !sameList(t0b, ofTile(pre0, 0));
                            for (int j = 1; j < 16; ++j) eqRest = eqRest && sameList(ofTile(blkN[0].second, j), ofTile(pre0, j)); }
                        check(accN == 1 && sameList(pre0, pre0) && r0 > 0 && d0 && eqRest,
                              L"P522 negative control: tile 0 fed all-zero flows (seeds kept) -> its blocks differ from the CPU path's; tiles 1-15 equal bit for bit",
                              std::format(L"tile 0: {} blocks (CPU path {}), differ {}; tiles 1-15 equal {}", n0, r0, int(d0), int(eqRest)));
                        for (auto& l : l5) if (l.find(" measured (") != std::string::npos || l.find("final table") != std::string::npos) printf("  %.300s\n", l.c_str());
                    }
                }
            }
        }
        // P513: a clean clip publishes nothing (Publishable: not abstain AND any level > 0); the P510 early-grain-then-final-abstain case as a standing check
        {
            namespace gm = pushmpc::grainmeter;
            wprintf(L"\n[P513: a clean clip publishes nothing; early grain then final abstain]\n");
            gm::ref::Result rc; rc.clip = "clean"; gm::ref::Result rg; rg.clip = "grain"; gm::ref::Result r1 = rg; r1.b[3].levelOut = 2.5;
            double s0[6], s1[6], s2[6]; for (double* v : {s0, s1, s2}) for (int b = 0; b < 6; ++b) v[b] = 7.0;
            const bool pc = gm::Worker::Publishable(rc, s0), pg = gm::Worker::Publishable(rg, s1), p1 = gm::Worker::Publishable(r1, s2);
            bool g5 = !pc && !pg && p1 && s2[3] == 2.5; for (int b = 0; b < 6; ++b) g5 = g5 && s0[b] == 0.0 && s1[b] == 0.0 && (b == 3 || s2[b] == 0.0);
            check(g5, L"P513 G5 merge levels: clean clip (all levels 0) -> none (all 0); every level 0 -> none; one level > 0 -> published");
            // through the Worker (4 tile threads) on the P485 base frames (PUSHMPC_TEST_GRAIN_BASE = its data folder: S04_00 S08_00 S04_10 S08_10 / t.frames.f32)
            const char* bp = std::getenv("PUSHMPC_TEST_GRAIN_BASE");
            static const char* kNames[4] = {"S04_00", "S08_00", "S04_10", "S08_10"};
            std::vector<float> base[4]; bool okB = bp != nullptr;
            for (int d = 0; okB && d < 4; ++d) { base[d].resize(size_t(3) * 512 * 512); std::ifstream f(std::format("{}/{}/t.frames.f32", bp, kNames[d]), std::ios::binary);
                okB = bool(f.read(reinterpret_cast<char*>(base[d].data()), std::streamsize(base[d].size() * 4))); }
            if (!bp) wprintf(L"  grain meter clean / abstain arms: NOT RUN (set PUSHMPC_TEST_GRAIN_BASE to the P485 data folder to run them)\n");
            else if (!okB) check(false, L"P513 grain meter base frames (PUSHMPC_TEST_GRAIN_BASE) not readable");
            else {
                // cell (t, j) = dump (t + j) % 4 (P510 layout); CLEAN = rint(base) (== the P496 clean tiles bit for bit); FLAT = base + N(0, sigma) (P510 recipe, seed 5103)
                auto cell = [&](double sig, uint32_t seed, int t, int j, int s, std::vector<uint16_t>& out) {
                    const int d = (t + j) % 4; out.resize(size_t(512) * 512); const float* f = base[d].data() + size_t(s) * 512 * 512;
                    std::mt19937_64 r(seed * 1000003ull + uint64_t(t) * 4099 + uint64_t(j) * 131 + uint64_t(s)); std::normal_distribution<double> nd(0.0, 1.0);
                    for (size_t i = 0; i < out.size(); ++i) out[i] = uint16_t(std::clamp(std::rint(sig > 0 ? double(f[i]) + nd(r) * sig : double(f[i])), 0.0, 1023.0)); };
                struct ArmOut { bool lv3 = true, lv4 = true; double sd3[6] = {}, sd4[6] = {}; std::vector<gm::Worker::EarlyTable> early; std::vector<std::pair<uint64_t, gm::ref::Result>> res; std::vector<std::string> lines; int acc = 0; };
                auto arm = [&](double sig, ArmOut& o) {   // sig 0: clean t0-3; sig > 0: flat noise t0-2, clean t3
                    std::mutex m; gm::Worker w([&](const std::string& l) { std::lock_guard g(m); o.lines.push_back(l); }, {}, 4);
                    std::vector<uint8_t> st(size_t(2048) * 2 * 6144); std::vector<uint16_t> c;
                    for (int t = 0; t < 4; ++t) {
                        for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) {
                            cell(t == 3 ? 0.0 : sig, 5103, t, j, s, c);
                            for (int y = 0; y < 512; ++y) memcpy(st.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + y) * 4096 + size_t(j % 4) * 1024, c.data() + size_t(y) * 512, 1024);
                        }
                        o.acc += w.Submit(1, t, st.data(), 4096, gm::Sample::U16Codes, nullptr);
                        if (t == 2) { w.WaitIdleFor(std::chrono::milliseconds(600000)); o.lv3 = w.Levels(1, o.sd3); }
                    }
                    w.Drain(); o.lv4 = w.Levels(1, o.sd4); o.res = w.Results(); o.early = w.Early(); };
                ArmOut oc, of; const auto t0 = std::chrono::steady_clock::now();
                { std::thread a([&] { arm(0.0, oc); }), b([&] { arm(1.6, of); }); a.join(); b.join(); }
                const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                auto zero = [](const double* v) { for (int b = 0; b < 6; ++b) if (v[b] != 0.0) return false; return true; };
                int notPub = 0; for (auto& l : oc.lines) notPub += l.find("early levels (") != std::string::npos && l.find("not published (clean") != std::string::npos;
                const bool cOk = oc.acc == 4 && oc.early.size() == 1 && oc.early[0].res.clip == "clean" && oc.res.size() == 1 && oc.res[0].second.clip == "clean"
                                 && !oc.lv3 && !oc.lv4 && zero(oc.sd3) && zero(oc.sd4) && notPub == 1;
                check(cOk, L"P513 clean clip through the worker (4 threads): early and final clip clean, Levels false and all 0 after triplet 3 and 4",
                      std::format(L"early {} final {}, after t3 {} after t4 {}, 'not published (clean' early lines {}", oc.early.empty() ? L"-" : std::wstring(oc.early[0].res.clip.begin(), oc.early[0].res.clip.end()),
                                  oc.res.empty() ? L"-" : std::wstring(oc.res[0].second.clip.begin(), oc.res[0].second.clip.end()), int(oc.lv3), int(oc.lv4), notPub));
                bool eqE = of.early.size() == 1; double sdE[6] = {};
                if (eqE) { gm::Worker::Publishable(of.early[0].res, sdE); for (int b = 0; b < 6; ++b) eqE = eqE && std::bit_cast<uint64_t>(sdE[b]) == std::bit_cast<uint64_t>(of.sd3[b]); }
                const double kP510[3] = {1.771, 1.705, 1.751}; bool kn = true; for (int b = 0; b < 3; ++b) kn = kn && std::fabs(of.sd3[b] - kP510[b]) < 5e-4;
                const bool fOk = of.acc == 4 && eqE && of.early[0].res.clip == "grain" && of.lv3 && kn && !of.lv4 && zero(of.sd4) && of.res.size() == 1 && of.res[0].second.clip == "abstain";
                check(fOk, L"P513 flat sigma 1.6 (triplets 1-3) then clean: early grain published (== its table, = P510), final abstain -> Levels false, all 0",
                      std::format(L"after t3 {} {:.6f} {:.6f} {:.6f}, after t4 {} all 0 {}, final clip {}, wall {:.1f} s (shared PC, indicative)", int(of.lv3), of.sd3[0], of.sd3[1], of.sd3[2], int(of.lv4), int(zero(of.sd4)),
                                  of.res.empty() ? L"-" : std::wstring(of.res[0].second.clip.begin(), of.res[0].second.clip.end()), wall));
                for (auto* v : {&oc.lines, &of.lines}) for (auto& l : *v) if (l.find("early levels (") != std::string::npos || l.find(" measured (") != std::string::npos) printf("  %.300s\n", l.c_str());
            }
        }
        wprintf(L"  P71: %d failed\n", p71Fails);
    }
    // P814: the on-screen status text (PushMpcOsdText.h): full names, versions, the width guard, the off path, the change line
    int osdFails = 0;
    {
        wprintf(L"P814 on-screen status text:\n");
        auto check = [&](bool ok, const wchar_t* what, const std::wstring& got) { wprintf(L"  %-74ls [%ls]  %ls\n", what, ok ? L"PASS" : L"FAIL", got.c_str()); osdFails += ok ? 0 : 1; };
        auto one = [](wchar_t) { return 1.0; };
        const double wide = 1e9;
        Gpu nv;   // RTX 50 (default)
        Gpu amd = Family(kRdna4, L"Radeon");
        auto fgOnly = [](FgMethod m, int mult, int q, const wchar_t* ver) { OsdState s; s.fg = true; s.fgMethod = m; s.multiplier = mult; s.fgQuality = q; s.fgVersion = ver; return s; };
        struct FgRow { FgMethod m; int q; const Gpu* g; const wchar_t* ver; const wchar_t* want; };
        const FgRow fgRows[] = {
            { FgMethod::Dlssg, 0, &nv, L"310.2.1", L"3x DLSS Frame Generation 310.2.1 \u00B7 240 fps" },
            { FgMethod::Dlssg, kDlssgLiteQ, &nv, L"310.2.1", L"3x DLSS Frame Generation 310.2.1 FG Lite \u00B7 240 fps" },
            { FgMethod::Vfg, 2, &nv, L"TensorRT", L"3x NVIDIA Frame Generation (VFG) TensorRT High \u00B7 240 fps" },
            { FgMethod::Vfg, 1, &amd, L"", L"3x DirectML VFG (Experimental) Medium \u00B7 240 fps" },
            { FgMethod::PushFlow, 2, &nv, L"", L"3x PushFlow Quality \u00B7 240 fps" },
            { FgMethod::Fsr, 0, &nv, L"3.1.4", L"3x AMD FSR Frame Generation 3.1.4 \u00B7 240 fps" },
            { FgMethod::AmdFrc, 0, &amd, L"", L"3x AMD Fluid Motion \u00B7 240 fps" },
            { FgMethod::Nvof, 0, &nv, L"", L"3x NVIDIA Optical Flow FG \u00B7 240 fps" },
            { FgMethod::XeFg, 0, &nv, L"2.1.0", L"3x Intel XeSS Frame Generation 2.1.0 \u00B7 240 fps" },
            { FgMethod::Vpl, 0, &nv, L"", L"3x Intel VPL Frame Interpolation \u00B7 240 fps" },
            { FgMethod::HelixFg, 0, &nv, L"", L"3x HelixSR Frame Generation \u00B7 240 fps" },
        };
        for (const auto& r : fgRows) {
            const std::wstring t = FitOsdLine(OsdRunSegments(fgOnly(r.m, 3, r.q, r.ver), *r.g, 240.0), one, wide);
            check(t == r.want, L"P814 frame generation: full name + version + quality", t);
        }
        auto srOnly = [](Upscaler u, int lvl, int model, const wchar_t* ver) { OsdState s; s.sr = true; s.srMethod = u; s.srLevel = lvl; s.animeModel = model; s.srVersion = ver; return s; };
        struct SrRow { Upscaler u; int lvl, model; const wchar_t* ver; const wchar_t* want; };
        const SrRow srRows[] = {
            { Upscaler::Rtx, 4, -1, L"1.5.2", L"RTX Video Super Resolution 1.5.2 level 4 \u00B7 60 fps" },
            { Upscaler::Rtx, 3, -1, L"", L"RTX Video Super Resolution level 3 \u00B7 60 fps" },
            { Upscaler::Fsr, 0, -1, L"1.0", L"AMD FSR 1.0 \u00B7 60 fps" },
            { Upscaler::Nis, 0, -1, L"", L"NVIDIA Image Scaling \u00B7 60 fps" },
            { Upscaler::Xess, 0, -1, L"2, 1, 0, 0", L"Intel XeSS Super Resolution 2.1.0.0 \u00B7 60 fps" },
            { Upscaler::IntelVsr, 0, -1, L"", L"Intel Video Super Resolution \u00B7 60 fps" },
            { Upscaler::Anime, 0, 3, L"pmml 1", L"ArtCNN C4F32 pmml 1 \u00B7 60 fps" },
        };
        for (const auto& r : srRows) {
            const std::wstring t = FitOsdLine(OsdRunSegments(srOnly(r.u, r.lvl, r.model, r.ver), nv, 60.0), one, wide);
            check(t == r.want, L"P814 upscaler: full name + version (+ RTX VSR level, never as a version)", t);
        }
        OsdState full = fgOnly(FgMethod::Dlssg, 3, 0, L"310.2.1"); full.sr = true; full.srMethod = Upscaler::Rtx; full.srLevel = 4; full.srVersion = L"1.5.2";
        full.hdr = true; full.vrr = true; full.battery = true;
        const std::wstring fl = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, wide);
        check(fl == L"3x DLSS Frame Generation 310.2.1 \u00B7 RTX Video Super Resolution 1.5.2 level 4 \u00B7 240 fps \u00B7 SDR\u2192HDR \u00B7 VRR \u00B7 battery"
              && int(fl.size()) <= kOsdLineChars && OsdGlyphsOk(fl), L"P814 everything on: one line under the cap, atlas glyphs only", fl);
        // width guard: versions from the end first, then whole segments, never a cut name
        const std::wstring g1 = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, double(fl.size() - 1));
        check(g1 == L"3x DLSS Frame Generation 310.2.1 \u00B7 RTX Video Super Resolution level 4 \u00B7 240 fps \u00B7 SDR\u2192HDR \u00B7 VRR \u00B7 battery", L"P814 width guard: the last version goes first", g1);
        const std::wstring g2 = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, double(g1.size() - 1));
        check(g2 == L"3x DLSS Frame Generation \u00B7 RTX Video Super Resolution level 4 \u00B7 240 fps \u00B7 SDR\u2192HDR \u00B7 VRR \u00B7 battery", L"P814 width guard: then the earlier version", g2);
        const std::wstring g3 = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, double(g2.size() - 1));
        check(g3 == L"3x DLSS Frame Generation \u00B7 RTX Video Super Resolution level 4 \u00B7 240 fps \u00B7 SDR\u2192HDR \u00B7 VRR", L"P814 width guard: then whole segments from the end", g3);
        const std::wstring g4 = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, 30.0);
        check(g4 == L"3x DLSS Frame Generation", L"P814 width guard: narrow: the first name whole", g4);
        const std::wstring g5 = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, wide, 40);
        check(g5 == L"3x DLSS Frame Generation", L"P814 width guard: the character cap uses the same order", g5);
        // off path, line 2
        const std::wstring off1 = FitOsdLine(OsdOffSegments(false, L""), one, wide);
        check(off1 == L"PushMPC \u00B7 off", L"P814 off (disabled): unchanged", off1);
        const std::wstring off2 = FitOsdLine(OsdOffSegments(true, L"the source is not supported: 4:4:4 \u2026 10-bit"), one, 40.0);
        check(off2 == L"PushMPC \u00B7 off: the source is not..." && OsdGlyphsOk(off2), L"P814 off (reason): shortened at a word, ASCII only", off2);
        OsdVersions ver; ver.pushmpc = L"1.0.0"; ver.engine = L"Veyra 2.2.4 with PushMPC changes"; ver.driver = L"591.44"; ver.driverVendor = L"NVIDIA";
        const std::wstring l2 = FitOsdLine(OsdVersionSegments(ver), one, wide);
        check(l2 == L"PushMPC 1.0.0 \u00B7 Veyra 2.2.4 \u00B7 NVIDIA driver 591.44", L"P814 line 2: PushMPC, the engine (suffix dropped), the driver", l2);
        OsdVersions v2; v2.pushmpc = L"1.0.0"; v2.engine = L"PushFPS 4.5.9"; v2.engineCore = L"pc-17";
        const std::wstring l2b = FitOsdLine(OsdVersionSegments(v2), one, wide);
        check(l2b == L"PushMPC 1.0.0 \u00B7 PushFPS 4.5.9 \u00B7 core pc-17", L"P814 line 2: an older core's PushFPS name, the engine's own string", l2b);
        OsdVersions v3; v3.pushmpc = L"1.0.0";
        const std::wstring l2c = FitOsdLine(OsdVersionSegments(v3), one, wide);
        check(l2c == L"PushMPC 1.0.0", L"P814 line 2: engine and driver unknown: nothing made up", l2c);
        const std::wstring l2d = FitOsdLine(OsdVersionSegments(ver), one, 30.0);
        check(l2d == L"PushMPC \u00B7 Veyra", L"P814 line 2 width guard: versions from the end, then segments", l2d);
        // the change line: only what changed, "was \u2192 now", plus the plain reason
        const OsdState d3 = fgOnly(FgMethod::Dlssg, 3, 0, L"310.2.1");
        OsdState d2 = d3; d2.multiplier = 2;
        OsdState a = d3; a.sr = true; a.srMethod = Upscaler::Rtx; a.srLevel = 4; OsdState b = d2; b.sr = true; b.srMethod = Upscaler::Rtx; b.srLevel = 3;
        const std::wstring c1 = FitOsdLine(OsdChangeSegments(a, b, nv, OsdWhy::GpuOver), one, wide);
        check(c1 == L"3x \u2192 2x DLSS Frame Generation \u00B7 RTX Video Super Resolution level 4 \u2192 3 \u00B7 why: the GPU could not keep up", L"P814 change: multiplier and VSR level, the reason", c1);
        const OsdState pf = fgOnly(FgMethod::PushFlow, 3, 2, L"");
        const std::wstring c2 = FitOsdLine(OsdChangeSegments(pf, d3, nv, OsdWhy::Setting), one, wide);
        check(c2 == L"3x PushFlow Quality \u2192 3x DLSS Frame Generation \u00B7 why: you changed a setting", L"P814 change: method switch, full names on both sides", c2);
        OsdState pfb = pf; pfb.fgQuality = 1;
        const std::wstring c3 = FitOsdLine(OsdChangeSegments(pf, pfb, nv, OsdWhy::GpuCost), one, wide);
        check(c3 == L"3x PushFlow Quality \u2192 Balanced \u00B7 why: the GPU's measured load changed", L"P814 change: quality only", c3);
        OsdState none; OsdState an = none; an.sr = true; an.srMethod = Upscaler::Anime; an.animeModel = 0; an.hdr = true;
        const std::wstring c4 = FitOsdLine(OsdChangeSegments(none, an, nv, OsdWhy::Content, L"hand-drawn animation"), one, wide);
        check(c4 == L"upscaling off \u2192 ArtCNN C4F16 \u00B7 SDR\u2192HDR off \u2192 on \u00B7 why: the picture was measured: hand-drawn animation", L"P814 change: upscaler on, SDR to HDR on (P814b: the measurement's finding)", c4);
        const std::wstring c5 = FitOsdLine(OsdChangeSegments(d3, OsdState{}, nv, OsdWhy::Display), one, wide);
        check(c5 == L"3x DLSS Frame Generation \u2192 frame generation off \u00B7 why: the display changed", L"P814 change: frame generation off", c5);
        OsdState v1 = d3; v1.fgVersion = L"other";
        check(OsdChangeSegments(d3, v1, nv, OsdWhy::GpuRoom).empty(), L"P814 change: nothing shown changed (a version only): no change line", L"(empty)");
        struct WhyRow { OsdWhy w; const wchar_t* want; };
        const WhyRow whys[] = { { OsdWhy::Setting, L"you changed a setting" }, { OsdWhy::Display, L"the display changed" }, { OsdWhy::SourceRate, L"the video's frame rate changed" },
                                { OsdWhy::GpuOver, L"the GPU could not keep up" }, { OsdWhy::GpuRoom, L"the GPU has room for more" }, { OsdWhy::GpuCost, L"the GPU's measured load changed" },
                                { OsdWhy::Content, L"the picture was measured" }, { OsdWhy::HeldArmed, L"repeated frames found in the video" },
                                { OsdWhy::HeldDisarmed, L"no more repeated frames in the video" }, { OsdWhy::HeldGrew, L"handling repeated frames costs more now" },
                                { OsdWhy::Open, L"a new video started" },
                                // P814b: the paths split out (delivery check, playback speed, battery / mains, VRR)
                                { OsdWhy::DeliveryCheck, L"frames were not delivered in time" }, { OsdWhy::PlaybackRate, L"the playback speed changed" },
                                { OsdWhy::Battery, L"switched to battery" }, { OsdWhy::Mains, L"back on mains power" }, { OsdWhy::Vrr, L"variable refresh (VRR) changed" },
                                { OsdWhy::DeliveryOk, L"frames are delivered in time again" } };
        for (const auto& r : whys) {
            const std::wstring t = FitOsdLine(OsdChangeSegments(d3, d2, nv, r.w), one, wide);
            check(t == std::wstring(L"3x \u2192 2x DLSS Frame Generation \u00B7 why: ") + r.want && OsdGlyphsOk(t), L"P814 change reason: plain words, one per path", t);
        }
        check(OsdVer(L"  3, 10, 2, 1 ") == L"3.10.2.1" && OsdVer(L"5\u00E9.1") == L"5.1" && OsdVer(std::wstring(40, L'9')).empty()
              && OsdVer(L"31.0.15.5222-hotfix-build-777") == L"31.0.15.5222-hotfix",
              L"P814 version text: ASCII, trimmed, dotted, capped at a separator (never a cut number)", OsdVer(L"  3, 10, 2, 1 "));
        const std::wstring offc = FitOsdLine(OsdOffSegments(true, L"3840x2160, 60 fps is not supported"), one, wide);
        check(offc == L"PushMPC \u00B7 off: 3840x2160, 60 fps is not supported", L"P814 off reason: commas stay (dotting is for versions only)", offc);
        const OsdState dl = fgOnly(FgMethod::Dlssg, 3, kDlssgLiteQ, L"");
        const std::wstring q1 = FitOsdLine(OsdChangeSegments(d3, dl, nv, OsdWhy::GpuOver), one, wide);
        check(q1 == L"3x DLSS Frame Generation \u2192 3x DLSS Frame Generation FG Lite \u00B7 why: the GPU could not keep up", L"P814 change: FG Lite on (an empty quality name: full form)", q1);
        const std::wstring q2 = FitOsdLine(OsdChangeSegments(dl, d3, nv, OsdWhy::GpuRoom), one, wide);
        check(q2 == L"3x DLSS Frame Generation FG Lite \u2192 3x DLSS Frame Generation \u00B7 why: the GPU has room for more", L"P814 change: FG Lite off", q2);
        const OsdState fs1 = fgOnly(FgMethod::Fsr, 2, 1, L""), fs2 = fgOnly(FgMethod::Fsr, 2, 2, L"");
        check(OsdChangeSegments(fs1, fs2, nv, OsdWhy::GpuCost).empty(), L"P814 change: a quality number the method does not show: no change line", L"(empty)");
        OsdState big = fgOnly(FgMethod::PushFlow, 4, 2, L""); big.sr = true; big.srMethod = Upscaler::Rtx; big.srLevel = 4;
        OsdState big2 = d2; big2.sr = true; big2.srMethod = Upscaler::Anime; big2.animeModel = 3; big2.hdr = true;
        const std::wstring cw = FitOsdLine(OsdChangeSegments(big, big2, nv, OsdWhy::Content), one, 90.0);
        check(cw.size() <= 90 && cw.ends_with(L"why: the picture was measured") && cw.starts_with(L"4x PushFlow Quality \u2192 2x DLSS"),
              L"P814 change width guard: parts dropped from the end, the why always kept", cw);
        const auto an2 = FitOsdLine(OsdAutoNowSegments({ L"", L"measuring the GPU cost of 3x", L"anime check: 0.92, anime", L"third" }), one, wide);
        check(an2 == L"Auto now: measuring the GPU cost of 3x \u00B7 anime check: 0.92, anime", L"P814 Auto now line: at most two phrases, empty ones skipped", an2);
        const auto ls = FitOsdLines({ OsdRunSegments(d3, nv, 240.0), {}, OsdVersionSegments(ver), OsdChangeSegments(d3, d2, nv, OsdWhy::GpuOver) }, one, wide);
        check(ls.size() == 3 && ls[1] == l2 && ls[2] == L"3x \u2192 2x DLSS Frame Generation \u00B7 why: the GPU could not keep up", L"P814 lines: in order, an empty line skipped", ls.empty() ? L"" : ls[0]);
        OsdLinesIn li; li.run = OsdRunSegments(d3, nv, 240.0); li.versions = OsdVersionSegments(ver); li.autoNow = OsdAutoNowSegments({ L"steady, nothing to check" });
        li.facts = { { L"1920x1080 23.976 fps", L"", L"" } }; li.stats = { { { L"frame time", L"", L"" } } };
        const size_t nb = FitOsdLines(OsdLinesFor(OsdDetail::Basic, li), one, wide).size(), nd = FitOsdLines(OsdLinesFor(OsdDetail::Detailed, li), one, wide).size(),
                     ns = FitOsdLines(OsdLinesFor(OsdDetail::Stats, li), one, wide, 8).size();
        check(nb == 2 && nd == 4 && ns == 5, L"P814 Detail levels: Basic 2 (no change now), Detailed + Auto now + facts, Stats + its block", std::format(L"{} {} {}", nb, nd, ns));
        // P836: every "Auto now" phrase, one per state the filter has
        {
            const std::pair<OsdNowItem, const wchar_t*> rows[] = {
                { { OsdNow::Steady }, L"steady, nothing to check" },
                { { OsdNow::FgLevel2 }, L"GPU busy: no generated frames for now" },
                { { OsdNow::FgLevel1 }, L"GPU busy: 2x for now" },
                { { OsdNow::DeliveryCap, 3 }, L"at most 3x: frames came late" },
                { { OsdNow::UpgradeCheck, 4 }, L"checking that the step up holds" },   // P846: no number
                { { OsdNow::InterlaceCheck }, L"checking for interlacing" },
                { { OsdNow::PictureCheck, 3.2, 5, L"drawn animation" }, L"checking the picture: drawn animation (3 of 5 s)" },
                { { OsdNow::PictureMeasure }, L"measuring the picture" },
                { { OsdNow::GpuMeasure }, L"measuring the GPU time" },
                { { OsdNow::SpeedTest }, L"testing PushFlow's speed" },
                { { OsdNow::UpgradeBlocked, 4 }, L"waiting to retry the step up (4 min)" },
                { { OsdNow::None }, L"" },
            };
            for (const auto& [item, want] : rows) {
                const std::wstring got = OsdNowText(item);
                const std::wstring name = std::format(L"P836 Auto now phrase {}: \"{}\"", int(item.kind), want);
                check(got == want && OsdGlyphsOk(got), name.c_str(), got);
            }
            const auto ph0 = OsdNowPhrases({});
            check(ph0.size() == 1 && ph0[0] == L"steady, nothing to check", L"P836 Auto now: nothing true -> steady", ph0.empty() ? L"" : ph0[0]);
            const auto ph = OsdNowPhrases({ { OsdNow::FgLevel1 }, { OsdNow::None }, { OsdNow::InterlaceCheck }, { OsdNow::GpuMeasure } });
            check(ph.size() == 2 && ph[0] == L"GPU busy: 2x for now" && ph[1] == L"checking for interlacing", L"P836 Auto now: the first two true states, in order", ph.empty() ? L"" : ph[0]);
            const auto an = FitOsdLine(OsdAutoNowSegments(ph), one, wide);
            check(an.starts_with(L"Auto now: GPU busy: 2x for now") && an.ends_with(L"checking for interlacing"), L"P836 Auto now line", an);
            check(OsdCadence(23.976, false, false) == L"24p" && OsdCadence(59.94, true, false) == L"interlaced" && OsdCadence(29.97, false, true) == L"3:2 telecine"
                  && OsdCadence(0, false, false).empty(), L"P836 cadence words", OsdCadence(23.976, false, false));
            OsdFacts f; f.srcW = 1920; f.srcH = 1080; f.srcFps = 23.976; f.cadence = L"24p"; f.outW = 3840; f.outH = 2160; f.outFps = 71.9;
            f.gpuMs = 9.44; f.intervalMs = 41.71; f.dropGen = 2; f.dropReal = 0; f.hdrOut = true; f.peakNits = 1000; f.picture = L"drawn animation";
            const auto fs = OsdFactsSegments(f);
            check(fs.size() == 5 && fs[0].name == L"1920x1080 23.976 fps \u2192 3840x2160 72 fps" && fs[1].name == L"GPU 9.4 of 41.7 ms"
                  && fs[2].name == L"dropped in 10 s: 2 generated, 0 real" && fs[3].name == L"SDR\u2192HDR 1000 nits" && fs[4].name == L"drawn animation",
                  L"P846 facts line: source -> output, GPU, drops over 10 s (before HDR and picture), HDR, picture", fs.size() > 2 ? fs[2].name : L"");
            OsdFacts f0; const auto fs0 = OsdFactsSegments(f0);
            check(fs0.size() == 2 && fs0[0].name == L"GPU time not measured yet" && fs0[1].name == L"SDR", L"P836 facts line: nothing known -> no made-up numbers", fs0.empty() ? L"" : fs0[0].name);
            {   // P846: the usual facts line fits 128 chars with the drops; a long one loses the picture / HDR before the drops
                OsdFacts fu = f; fu.peakNits = 0;
                const std::wstring lu = FitOsdLine(OsdFactsSegments(fu), one, 1e9);
                OsdFacts fl = f; fl.srcW = 3840; fl.srcH = 2160; fl.srcFps = 29.97; fl.cadence = L"3:2 telecine"; fl.outFps = 239.8; fl.dropGen = 1234; fl.dropReal = 56;
                fl.hdrIn = true; fl.gpuMs = 12.34; fl.intervalMs = 33.37;
                const std::wstring ll = FitOsdLine(OsdFactsSegments(fl), one, 128.0);
                check(lu.size() <= 128 && lu.find(L"dropped in 10 s: 2 generated, 0 real") != std::wstring::npos && lu.ends_with(L"drawn animation")
                      && ll.size() <= 128 && ll.find(L"dropped in 10 s: 1234 generated, 56 real") != std::wstring::npos && ll.find(L"3:2 telecine") != std::wstring::npos,
                      L"P846 facts line <= 128 chars with the drops (usual and long case)", std::format(L"{} / {}: {}", lu.size(), ll.size(), ll));
                check(OsdFactsSegments([&] { OsdFacts h = f; h.hdrIn = true; h.hdrOut = false; return h; }())[3].name == L"HDR\u2192SDR"
                      && OsdFactsSegments([&] { OsdFacts h = f; h.hdrIn = true; h.peakNits = 0; return h; }())[3].name == L"HDR",
                      L"P846 facts HDR words: HDR->SDR, HDR", L"");
            }
            {   // P846: drops over the last 10 s from a cumulative count; reset per file
                OsdRecent r; long long c = 0; bool ok = r.Recent(5) == 0;
                for (int t = 0; t <= 30; ++t) { if (t == 3) c += 4; if (t == 20) c += 1; r.Add(100.0 + t, c);
                    if (t == 5) ok = ok && r.Recent(c) == 4; if (t == 15) ok = ok && r.Recent(c) == 0; if (t == 22) ok = ok && r.Recent(c) == 1; }
                r.Add(130.5, c + 9); ok = ok && r.Recent(c + 9) == 9;   // a count between samples shows at once
                r.Reset(); r.Add(200.0, 0); ok = ok && r.Recent(3) == 3;
                check(ok, L"P846 drops over the last 10 s: window slides, counts between samples show, reset per file", L"");
            }
            std::vector<double> iv(80, 10.0); iv[40] = 21.0; iv[79] = 16.0;
            const std::wstring g = OsdFrameGraph(iv, 10.0);
            check(g.size() == 40 && g[20] == L'=' && g[39] == L'-' && g[0] == L'_' && OsdFrameGraph({}, 10.0).empty(), L"P836 frame-time graph: ASCII marks per slice, worst interval", g);
            OsdStats st; st.inFps = 23.976; st.cadence = L"24p"; st.format = L"NV12"; st.outFps = 71.9; st.queue = 2; st.gpuMs = 9.4; st.intervalMs = 41.7;
            st.intervalsMs = { 10.0, 10.0, 20.0, 12.0 }; st.targetMs = 10.0; st.late = 3; st.dropGen = 2; st.dropReal = 0; st.skippedIn = 0;
            const auto sl = OsdStatsLines(st);
            const auto j = [&](size_t i) { return i < sl.size() ? FitOsdLine(sl[i], one, wide) : std::wstring(); };
            check(sl.size() == 4 && j(0).starts_with(L"in 23.976 fps 24p NV12") && j(0).find(L"out 71.9 fps") != std::wstring::npos && j(0).find(L"queue 2") != std::wstring::npos
                  && j(1).starts_with(L"frame time 2 s: min 10.00 avg 13.00 max 20.00 ms") && j(2).find(L"out: 3 late, 2 + 0 dropped") != std::wstring::npos
                  && j(2).find(L"renderer") == std::wstring::npos && j(3).find(L"not visible to PushMPC") != std::wstring::npos,
                  L"P836 stats block: PushMPC's own numbers; no renderer counters unless read; display timing named as not visible", j(1));
            st.rdrDrawn = 100; st.rdrDropped = 1; st.intervalsMs.clear();
            const auto sl2 = OsdStatsLines(st);
            check(FitOsdLine(sl2[1], one, wide) == L"frame time: not measured yet" && FitOsdLine(sl2[2], one, wide).ends_with(L"renderer says: 100 drawn, 1 dropped"),
                  L"P836 stats block: the renderer's counters labelled as the renderer's; no frame times -> said so", FitOsdLine(sl2[2], one, wide));
            OsdLinesIn l8; l8.run = OsdRunSegments(d3, nv, 240.0); l8.versions = OsdVersionSegments(ver); l8.change = OsdChangeSegments(d3, d2, nv, OsdWhy::GpuOver);
            l8.autoNow = an.empty() ? std::vector<OsdSeg>{} : OsdAutoNowSegments(ph); l8.facts = fs; l8.stats = sl;
            const auto all = FitOsdLines(OsdLinesFor(OsdDetail::Stats, l8), one, wide, 8);   // P867: the old composer's cap (kOsdCbLines is 10 now)
            check(all.size() == 8 && all[2].find(L"why:") != std::wstring::npos && all.back().starts_with(L"in: 0 skipped"),
                  L"P836 Detailed + stats with a change line: 8 lines, the change line kept, the display-timing note is the one left out", all.empty() ? L"" : all.back());
            // P851: each fact once: GPU time only in the facts line; the picture class not in the facts line while "Auto now" checks it
            check(j(0).find(L"GPU") == std::wstring::npos, L"P851 stats line 1 has no GPU time (the facts line has it)", j(0));
            {
                OsdLinesIn lp; lp.facts = fs; lp.autoNow = OsdAutoNowSegments({ L"checking that the step up holds", L"checking the picture: drawn animation (3 of 5 s)" });
                const auto fp = FitOsdLines(OsdLinesFor(OsdDetail::Detailed, lp), one, 1e9);
                lp.autoNow = OsdAutoNowSegments({ L"steady, nothing to check" });
                const auto fq = FitOsdLines(OsdLinesFor(OsdDetail::Detailed, lp), one, 1e9);
                const auto count = [](const std::vector<std::wstring>& v, const wchar_t* w) { size_t n = 0; for (const auto& t : v) for (size_t p = t.find(w); p != std::wstring::npos; p = t.find(w, p + 1)) ++n; return n; };
                check(fp.size() == 2 && count(fp, L"drawn animation") == 1 && fp[1].find(L"GPU 9.4 of 41.7 ms") != std::wstring::npos
                      && fq.size() == 2 && count(fq, L"drawn animation") == 1 && fq[1].ends_with(L"drawn animation"),
                      L"P851 picture class once: left out of the facts while Auto now checks it, kept otherwise", fp.size() > 1 ? fp[1] : L"");
                OsdLinesIn lh; lh.run = { { L"72 fps", L"", L"" }, { L"SDR\u2192HDR", L"", L"" } };
                lh.facts = OsdFactsSegments([&] { OsdFacts h = f; h.peakNits = 0; return h; }());
                const auto fh = FitOsdLines(OsdLinesFor(OsdDetail::Detailed, lh), one, 1e9);
                check(fh.size() == 2 && count(fh, L"SDR\u2192HDR") == 1 && fh[1].ends_with(L"drawn animation") && fh[1].find(L"GPU 9.4") != std::wstring::npos,
                      L"P851 SDR->HDR once: line 1 has it, the facts line leaves it out", fh.size() > 1 ? fh[1] : L"");
            }
        }
        {   // P851: the step-down level in the change line, with a plain reason
            OsdState a; a.fg = true; a.fgMethod = FgMethod::Dlssg; a.multiplier = 3;
            OsdState b1 = a; b1.fgLevel = 1; OsdState b2 = a; b2.fgLevel = 2;
            const std::wstring s1 = FitOsdLine(OsdChangeSegments(a, b1, nv, OsdWhy::GpuOver), one, 1e9);
            const std::wstring s2 = FitOsdLine(OsdChangeSegments(b1, b2, nv, OsdWhy::GpuOver), one, 1e9);
            const std::wstring s0 = FitOsdLine(OsdChangeSegments(b2, a, nv, OsdWhy::DeliveryOk), one, 1e9);
            check(s1 == L"step-down level 0 \u2192 1: 2x for now \u00B7 why: the GPU could not keep up"
                  && s2 == L"step-down level 1 \u2192 2: no generated frames for now \u00B7 why: the GPU could not keep up"
                  && s0 == L"step-down level 2 \u2192 0: back to 3x \u00B7 why: frames are delivered in time again"
                  && OsdChangeSegments(a, a, nv, OsdWhy::GpuOver).empty() && OsdGlyphsOk(s1),
                  L"P851 change line: step-down level with a plain reason; no level change -> nothing", s1 + L" / " + s0);
        }
        // P814b: the box layout FillOsd and the picture tool share (advance 20 atlas px per glyph, cell 48, 1920x1080)
        {
            float adv[kOsdAtlasGlyphs][2] = {};
            for (auto& a : adv) { a[0] = 0.0f; a[1] = 20.0f; }
            const OsdLayout lo = OsdLayoutFor({ L"abc", L"abcdef", L"x" }, adv, 48.0f, 1920, 1080);
            const float sc = 1080.0f * 0.022f / 48.0f, pad = 0.35f * 48.0f * sc, mg = 1080.0f * 0.015f;
            check(lo.lines.size() == 3 && lo.lines[1].first == 3 && lo.lines[1].second == 6 && lo.glyphs.size() == 10 && lo.glyphs[4].x == 20.0f
                  && std::fabs(lo.box[2] - (mg + 2 * pad + 120.0f * sc)) < 1e-3f && std::fabs(lo.box[3] - (mg + 0.6f * pad + (OsdPitchAtlas(30.0f, 48.0f) + OsdPitchAtlas(26.0f, 48.0f) + 48.0f) * sc)) < 1e-3f,
                  L"P814b layout: the box as wide as the longest line; height (P871): headline pitch + row pitch + one cell for the last line", std::format(L"{} lines, box {:.1f} x {:.1f}", lo.lines.size(), lo.box[2], lo.box[3]));
            std::vector<std::wstring> many(12, L"a");
            check(OsdLayoutFor(many, adv, 48.0f, 1920, 1080).lines.size() == size_t(kOsdCbLines) && OsdLayoutFor({}, adv, 48.0f, 1920, 1080).box[2] == 0.0f
                  && OsdLayoutFor({ std::wstring(300, L'a') }, adv, 48.0f, 1920, 1080).glyphs.size() == size_t(kOsdLineChars),
                  L"P814b layout: at most the cbuffer's lines and glyphs; nothing to show = no box", L"");
            check(OsdGlyphIndex(L'A') == 33 && OsdGlyphIndex(0x00B7) == 95 && OsdGlyphIndex(0x2192) == 96 && OsdGlyphIndex(0x00E9) == '?' - 32,
                  L"P814b glyph index: ASCII, the dot, the arrow, else '?'", L"");
            // P864: colour marks + the five new glyphs
            check(OsdGlyphIndex(kOsdTimes) == 97 && OsdGlyphIndex(kOsdDot) == 98 && OsdGlyphIndex(kOsdUp) == 99 && OsdGlyphIndex(kOsdDown) == 100
                  && OsdGlyphIndex(kOsdBusy) == 101 && kOsdAtlasGlyphs == 102 && OsdGlyphIndex(0x25A0) == '?' - 32,
                  L"P864 glyph index: multiplication sign, dot, up, down, busy at 97..101; an unknown shape still '?'", L"");
            const std::wstring cm = OsdColMark(OsdCol::Warn) + L"ab" + OsdColMark(OsdCol::Text) + L"c";
            const OsdLayout lc = OsdLayoutFor({ cm, std::wstring(1, kOsdDot) + L"d" }, adv, 48.0f, 1920, 1080);
            check(lc.lines.size() == 2 && lc.lines[0].second == 3 && lc.glyphs.size() == 5 && lc.glyphs[0].glyph == OsdGlyphIndex(L'a') + 256 * 2
                  && lc.glyphs[1].glyph == OsdGlyphIndex(L'b') + 256 * 2 && lc.glyphs[1].x == 20.0f && lc.glyphs[2].glyph == OsdGlyphIndex(L'c')
                  && lc.glyphs[3].glyph == 98 && lc.glyphs[4].glyph == OsdGlyphIndex(L'd'),
                  L"P864 layout: a colour mark takes no glyph and no width, the code is glyph + 256 x colour, each line starts in colour 0",
                  std::format(L"{} glyphs, first code {}", lc.glyphs.size(), lc.glyphs.empty() ? -1 : lc.glyphs[0].glyph));
            auto one20 = [](wchar_t) { return 20.0; };
            const std::vector<OsdSeg> cs = { { L"ab", L"", L"" }, { L"cd", L"", L"", false, OsdCol::Warn } };
            const std::wstring cf = FitOsdLine(cs, one20, 20.0 * 7);   // "ab . cd" = 7 glyphs: fits only if the marks are free
            check(cf == L"ab \u00B7 " + OsdColMark(OsdCol::Warn) + L"cd" + OsdColMark(OsdCol::Text) && OsdGlyphsOk(cf)
                  && FitOsdLine(cs, one20, 20.0 * 7, 7) == cf && FitOsdLine(cs, one20, 20.0 * 6) == L"ab"
                  && OsdSegText({ L"x", L"", L"" }, true) == L"x" && OsdSegText({ L"", L"", L"", false, OsdCol::Bad }, true).empty(),
                  L"P864 width guard: colour marks count neither width nor characters; colour 0 adds no mark; an empty segment no stray marks", cf);
            check(OsdGlyphsOk(std::wstring(1, kOsdBusy) + kOsdUp + kOsdDown + kOsdTimes + kOsdDot + wchar_t(kOsdColMark + 7)) && !OsdGlyphsOk(std::wstring(1, wchar_t(kOsdColMark + 8)))
                  && kOsdPalette[0][0] == 0.93f && kOsdPalette[0][1] == 0.93f && kOsdPalette[0][2] == 0.93f,
                  L"P864 glyph check: the new glyphs and the eight colour marks pass (G2: + Line, Mark), a ninth mark does not; colour 0 = today's white", L"");
            {   // no green among the TEXT inks (design 6b-9): no entry before Line whose green clearly beats both red and blue
                bool green = false;
                for (int i = 0; i < int(OsdCol::Line); ++i) { const float* p = kOsdPalette[i]; green = green || (p[1] > p[0] + 0.05f && p[1] > p[2] + 0.05f); }
                check(!green, L"P864 palette: no green text ink (G2: green is only the graph line ink)", L"");
            }
            {   // G2 (m): the graph inks; Bad unchanged (reserved for dropped frames); every channel < 0.93 (no PQ clip)
                const float* l = kOsdPalette[int(OsdCol::Line)]; const float* m = kOsdPalette[int(OsdCol::Mark)]; const float* b = kOsdPalette[int(OsdCol::Bad)];
                bool under = true; for (int k = 0; k < 3; ++k) under = under && l[k] < 0.93f && m[k] < 0.93f;
                const bool ok = int(OsdCol::Count) == 8 && l[0] == 0x56 / 255.f && l[1] == 0xD3 / 255.f && l[2] == 0x64 / 255.f
                                && m[0] == 0xE5 / 255.f && m[1] == 0x53 / 255.f && m[2] == 0x4B / 255.f && b[0] == 0xCC / 255.f && b[1] == 0x79 / 255.f && b[2] == 0xA7 / 255.f && under;
                check(ok, L"G2 (m) palette 8: Line #56D364, Mark #E5534B, Bad #CC79A7 unchanged, graph inks < 0.93 per channel", L"");
            }
            {   // P865: the redesign's composer (new functions; the old rows above unchanged)
                const std::wstring W = OsdColMark(OsdCol::Warn), T = OsdColMark(OsdCol::Text), D = OsdColMark(OsdCol::Dim), B = OsdColMark(OsdCol::Busy);
                const std::wstring tab(1, kOsdTab), dsep = D + L" \u00B7 " + T, dot(1, kOsdDot);
                // tab: positional width (8.5 x 'M' = 170 at 20 per glyph), zero glyph in the layout, stripped for other readers
                const std::wstring tl = L"ab" + tab + L"c";
                const OsdLayout lt = OsdLayoutFor({ tl, std::wstring(12, L'a') + tab + L"c" }, adv, 48.0f, 1920, 1080);
                check(lt.glyphs.size() == 3 + 13 && lt.glyphs[2].x == 170.0f && lt.glyphs[2].glyph == OsdGlyphIndex(L'c') && lt.glyphs[15].x == 260.0f
                      && FitOsdLine({ { tl, L"", L"" } }, one20, 190.0) == tl && FitOsdLine({ { tl, L"", L"" } }, one20, 189.0).empty()
                      && FitOsdLine({ { tl, L"", L"" } }, one20, 190.0, 3) == tl && OsdGlyphsOk(tl) && !OsdIsColMark(kOsdTab) && OsdIsMark(kOsdTab),
                      L"P865 tab mark: jumps to the label column (or one space past a long label), no glyph, no char count", std::format(L"x {}", lt.glyphs.size() > 2 ? lt.glyphs[2].x : -1.0f));
                check(OsdStripMarks(W + L"a" + T + L"b" + tab + L"c" + D) == L"ab: c" && OsdStripMarks(L"plain") == L"plain",
                      L"P865 strip: colour marks gone and the tab reads ': ' for logs / status pages", OsdStripMarks(W + L"a" + T + L"b" + tab + L"c"));
                // the headline
                OsdState hs = d3; hs.sr = true; hs.srMethod = Upscaler::Rtx; hs.srLevel = 4; hs.hdr = true;
                OsdHeadIn hi; hi.st = hs; hi.srcFps = 23.976; hi.outFps = 71.928; hi.measuredFps = 71.9;
                const std::wstring h1 = FitOsdLine(OsdHeadlineSegments(hi, nv), one, wide);
                check(h1 == dot + L" 3x DLSS Frame Generation   RTX Video Super Resolution level 4   24 \u2192 72 fps   SDR\u2192HDR" && h1.find(L"310") == std::wstring::npos,
                      L"P865 headline: white dot, what runs WITHOUT versions, 24 -> 72 fps, SDR->HDR, three spaces between items", h1);
                OsdHeadIn hl = hi; hl.late10s = true; hl.st.vrr = true; hl.st.battery = true;
                const std::wstring h2 = FitOsdLine(OsdHeadlineSegments(hl, nv), one, wide);
                check(h2 == W + dot + T + L" 3x DLSS Frame Generation   RTX Video Super Resolution level 4   24 \u2192 " + W + L"71.9 fps" + T + L"   SDR\u2192HDR   VRR   battery",
                      L"P865 headline: late / dropped in 10 s -> amber dot and the measured rate in amber; VRR, battery", OsdStripMarks(h2));
                OsdHeadIn hd = hi; hd.st.fgLevel = 1;
                const std::wstring h3 = FitOsdLine(OsdHeadlineSegments(hd, nv), one, wide);
                OsdHeadIn ho; ho.off = true; ho.offEnabled = false;
                OsdHeadIn he; he.off = true; he.offWhy = L"the engine failed to start";
                const std::wstring h4 = FitOsdLine(OsdHeadlineSegments(ho, nv), one, wide), h5 = FitOsdLine(OsdHeadlineSegments(he, nv), one, wide);
                check(h3.starts_with(W + dot + T + L" 3x") && h3.ends_with(L"24 \u2192 72 fps   SDR\u2192HDR") && h4 == OsdColMark(OsdCol::Off) + dot + T + L" PushMPC off",
                      L"P865 headline: stepped down -> amber dot (target rate kept); off by choice: grey dot", OsdStripMarks(h4));
                check(h5 == OsdColMark(OsdCol::Bad) + L"!" + T + L" PushMPC off: the engine failed to start", L"P865 headline: off for an error: purple '!', the reason in text colour", OsdStripMarks(h5));
                OsdHeadIn hn; hn.srcFps = 24; hn.outFps = 24;
                const std::wstring h6 = FitOsdLine(OsdHeadlineSegments(hn, nv), one, wide);
                check(h6 == dot + L" 24 \u2192 24 fps", L"P865 headline: nothing runs -> dot + the rate (no leading separator)", h6);
                // the rows
                OsdFacts vf; vf.srcW = 1920; vf.srcH = 1080; vf.srcFps = 23.976; vf.cadence = L"24p"; vf.outW = 3840; vf.outH = 2160; vf.outFps = 71.9;
                const std::wstring rv1 = FitOsdLine(OsdVideoRow(vf), one, wide);
                OsdFacts vt = vf; vt.cadence = L"3:2 telecine";
                const std::wstring rv2 = FitOsdLine(OsdVideoRow(vt), one, wide);
                check(rv1 == D + L"Video" + T + tab + L"1920\u00D71080 23.976 fps \u2192 3840\u00D72160" && rv2.find(L"23.976 fps 3:2 telecine \u2192") != std::wstring::npos
                      && OsdVideoRow(OsdFacts{}).empty(),
                      L"P865 Video row: dim label, tab, sizes with the multiplication sign + source rate only (cadence when not plain)", OsdStripMarks(rv1));
                const std::wstring g1 = FitOsdLine(OsdGpuRow(9.4, 41.7), one, wide), g2 = FitOsdLine(OsdGpuRow(30.0, 41.7), one, wide), g3 = FitOsdLine(OsdGpuRow(0, 41.7), one, wide);
                check(g1 == D + L"PushMPC GPU" + T + tab + L"9.4 of 41.7 ms per source frame" && g2 == D + L"PushMPC GPU" + T + tab + W + L"30.0 of 41.7 ms per source frame" + T
                      && g3 == D + L"PushMPC GPU" + T + tab + L"-" && FitOsdLine(OsdGpuRow(29.2, 41.7), one, wide) == D + L"PushMPC GPU" + T + tab + W + L"29.2 of 41.7 ms per source frame" + T,
                      L"P865 PushMPC GPU row: per source frame, amber from 70 %, a dash when not measured", OsdStripMarks(g2));
                const std::wstring an = FitOsdLine(OsdAutoNowRow({ L"checking that the step up holds", L"measuring the picture", L"third" }), one, wide);
                const std::wstring as = FitOsdLine(OsdAutoNowRow(OsdNowPhrases({})), one, wide);
                check(an == D + L"Auto now" + T + tab + B + L"checking that the step up holds" + T + dsep + B + L"measuring the picture" + T
                      && as == D + L"Auto now" + T + tab + L"steady, nothing to check" && OsdAutoNowRow({}).empty(),
                      L"P865 Auto now row: blue while Auto works (two phrases, dim dot), text colour when steady", OsdStripMarks(an));
                check(FitOsdLine(OsdPictureRow(L"drawn animation", { L"measuring the picture" }), one, wide) == D + L"Picture" + T + tab + L"drawn animation"
                      && OsdPictureRow(L"drawn animation", { L"checking the picture: drawn animation (3 of 5 s)" }).empty() && OsdPictureRow(L"", {}).empty(),
                      L"P865 Picture row: only when Auto now does not already say it", L"");
                OsdVersions vv; vv.pushmpc = L"1.0.0"; vv.engine = L"Veyra 2.2.4 with PushMPC changes"; vv.driver = L"591.44"; vv.driverVendor = L"NVIDIA";
                const std::wstring vr1 = FitOsdLine(OsdVersionsRow(vv), one, wide);
                check(vr1 == D + L"Versions" + T + tab + D + L"PushMPC 1.0.0" + T + dsep + D + L"Veyra 2.2.4" + T + dsep + D + L"NVIDIA driver 591.44" + T
                      && FitOsdLine(OsdVersionsRow(vv), one, 30.0) == D + L"Versions" + T + tab + D + L"PushMPC" + T + dsep + D + L"Veyra" + T,
                      L"P865 Versions row: all dim, dim dots; the width guard still drops versions first", OsdStripMarks(vr1));
                // the change row
                const std::wstring ch1 = FitOsdLine(OsdChangeRowSegments(d3, d2, nv, OsdWhy::GpuOver), one, wide);
                const std::wstring ch2 = FitOsdLine(OsdChangeRowSegments(d2, d3, nv, OsdWhy::GpuRoom), one, wide);
                const std::wstring ch3 = FitOsdLine(OsdChangeRowSegments(d2, d3, nv, OsdWhy::Setting), one, wide);
                OsdState l1 = d3; l1.fgLevel = 1;
                const std::wstring ch4 = FitOsdLine(OsdChangeRowSegments(d3, l1, nv, OsdWhy::DeliveryCheck), one, wide);
                check(ch1 == W + std::wstring(1, kOsdDown) + L" 3x \u2192 2x DLSS Frame Generation" + T + L"   the GPU could not keep up"
                      && ch2 == std::wstring(1, kOsdUp) + L" 2x \u2192 3x DLSS Frame Generation   the GPU has room for more"
                      && ch3 == B + dot + T + L" 2x \u2192 3x DLSS Frame Generation   you changed a setting" && ch1.find(L"why") == std::wstring::npos
                      && ch4.starts_with(W + std::wstring(1, kOsdDown) + L" step-down level 0 \u2192 1: 2x for now" + T) && ch4.ends_with(L"   frames were not delivered in time")
                      && OsdChangeRowSegments(d3, d3, nv, OsdWhy::GpuOver).empty(),
                      L"P865 change row: amber down triangle for a step-down, up triangle, blue dot for a setting; no 'why:', reason in text colour", OsdStripMarks(ch1));
                // the line plan per Detail level
                OsdLinesV2In li; li.head = { { L"h", L"", L"" } }; li.video = { { L"v", L"", L"" } }; li.gpu = { { L"g", L"", L"" } }; li.autoNow = { { L"a", L"", L"" } };
                li.versions = { { L"r", L"", L"" } }; li.change = { { L"c", L"", L"" } }; li.stats = { { { L"s", L"", L"" } } };
                const auto pb = FitOsdLines(OsdLinesV2(OsdDetail::Basic, li), one, wide, kOsdCbLines);
                OsdLinesV2In li5 = li; li5.versionsInBasic = true;
                const auto pb5 = FitOsdLines(OsdLinesV2(OsdDetail::Basic, li5), one, wide, kOsdCbLines);
                const auto pd = FitOsdLines(OsdLinesV2(OsdDetail::Detailed, li), one, wide, kOsdCbLines);
                const auto ps = FitOsdLines(OsdLinesV2(OsdDetail::Stats, li), one, wide, kOsdCbLines);
                check(OsdJoin(pb) == L"h\nc" && OsdJoin(pb5) == L"h\nr\nc" && OsdJoin(pd) == L"h\nv\ng\na\nr\nc" && OsdJoin(ps) == L"h\nv\ng\na\nr\ns\nc",
                      L"P865 lines: Basic = headline + change (Versions only the first 5 s); Detailed rows; stats; the change row last", OsdJoin(pd));
                // P867: the line cap (10) never cuts the change row; Detailed shows the drops row, stats do not repeat it
                OsdLinesV2In lc = li; lc.drops = { { L"d", L"", L"" } }; lc.picture = { { L"p", L"", L"" } };
                for (int k = 0; k < 8; ++k) lc.stats.push_back({ { L"s" + std::to_wstring(k), L"", L"" } });
                const auto pc = FitOsdLines(OsdLinesV2(OsdDetail::Stats, lc), one, wide, kOsdCbLines);
                const auto pcd = FitOsdLines(OsdLinesV2(OsdDetail::Detailed, lc), one, wide, kOsdCbLines);
                check(kOsdCbLines == 10 && pc.size() == 10 && pc.front() == L"h" && pc.back() == L"c" && pc[8] == L"s1" && OsdJoin(pc).find(L"\nd\n") == std::wstring::npos
                      && OsdJoin(pcd) == L"h\nv\ng\na\np\nr\nd\nc" && FitOsdLines(OsdLinesV2(OsdDetail::Stats, lc, 3), one, wide, kOsdCbLines).size() == 3
                      && OsdJoin(FitOsdLines(OsdLinesV2(OsdDetail::Stats, lc, 3), one, wide, kOsdCbLines)) == L"h\nv\nc",
                      L"P867 cap 10: headline first, change row last, stats cut from the end; Detailed has the drops row, stats do not repeat it", OsdJoin(pc));
                // P867: the stats rows with named windows, no Display row
                OsdStats s7; s7.intervalsMs = { 10.0, 20.0 }; s7.targetMs = 13.0; s7.queue = 2; s7.late = 3; s7.dropGen = 2; s7.dropReal = 0; s7.skippedIn = 0;
                s7.rdrDrawn = 100; s7.rdrDropped = 1;
                const auto sr7 = OsdStatsRows(s7);
                const std::wstring r70 = sr7.size() == 3 ? FitOsdLine(sr7[0], one, wide) : L"", r71 = sr7.size() == 3 ? FitOsdLine(sr7[1], one, wide) : L"",
                                   r72 = sr7.size() == 3 ? FitOsdLine(sr7[2], one, wide) : L"";
                check(r70 == D + L"Delivery" + T + tab + L"interval, last 2 s: min 10.00 avg 15.00 max 20.00 ms" + dsep + L"queue 2"   // P906: exact (no text-art graph)
                      && r71 == D + L"Frames" + T + tab + W + L"since open: 3 late, 2 generated + 0 real dropped" + T
                      && r72 == D + L"Renderer" + T + tab + L"says 100 drawn, 1 dropped since open"
                      && OsdPlainText(sr7).find(L"isplay") == std::wstring::npos,
                      L"P867 stats rows: Delivery (last 2 s), Frames (since open, amber), Renderer (its own words); no Display row", OsdStripMarks(r70));
                {   // P906: a full 2 s window (osd_picture's 143 intervals, two spikes): numbers + queue only, no text-art graph marks
                    OsdStats s9; s9.targetMs = 1000.0 / (23.976 * 3.0); s9.queue = 2;
                    for (int i = 0; i < 143; ++i) s9.intervalsMs.push_back(i == 60 ? 27.8 : i == 110 ? 20.9 : 13.9);
                    const auto sr9 = OsdStatsRows(s9);
                    const std::wstring r90 = sr9.empty() ? L"" : FitOsdLine(sr9[0], one, wide), p90 = OsdStripMarks(r90);
                    check(!OsdFrameGraph(s9.intervalsMs, s9.targetMs).empty()
                          && r90 == D + L"Delivery" + T + tab + L"interval, last 2 s: min 13.90 avg 14.05 max 27.80 ms" + dsep + L"queue 2"
                          && p90.find_first_of(L"_=#") == std::wstring::npos,
                          L"P906 Delivery row: min / avg / max + queue, no text-art graph (graph A draws the intervals)", p90);
                }
                OsdStats s8; s8.late = 0; s8.dropGen = 0; s8.dropReal = 0; s8.skippedIn = 4;
                const auto sr8 = OsdStatsRows(s8);
                check(sr8.size() == 2 && OsdStripMarks(FitOsdLine(sr8[0], one, wide)) == L"Delivery: interval, last 2 s: not measured yet"
                      && FitOsdLine(sr8[1], one, wide) == D + L"Frames" + T + tab + L"since open: 0 late, 0 generated + 0 real dropped" + dsep + W + L"4 source frames skipped" + T
                      && OsdDropsRow(-1, 0, 0).empty(),
                      L"P867 stats rows: not measured said so; no drops = text colour; skipped source frames amber; no renderer counters = no row", FitOsdLine(sr8[1], one, wide));
                // P867: the plain text for other readers: each segment's own separator, marks stripped (tab -> ": ")
                const std::vector<std::vector<OsdSeg>> pl = { { { L"x", L"", L"" }, { L"y", L"", L"", false, OsdCol::Text, L"   " }, { L"z", L"", L"" } },
                                                              OsdRow(L"Auto now", { { L"a", L"", L"" }, { L"b", L"", L"", false, OsdCol::Busy } }) };
                check(OsdPlainText(pl) == L"x   y \u00B7 z\nAuto now: a \u00B7 b" && OsdPlainText(pl, false).find(B + L"b" + T) != std::wstring::npos && OsdPlainText({}).empty(),
                      L"P867 plain text: each segment's separator, colour and tab marks stripped; the key keeps them", OsdPlainText(pl));
                // advisor gaps on P865: the Video row's output-only branch; the change direction for FG / SR on and off and a falling level
                OsdFacts fo; fo.outW = 3840; fo.outH = 2160;
                OsdState fOff = d3; fOff.fg = false; OsdState sA = d3; sA.sr = false; OsdState sB = sA; sB.sr = true;
                OsdState lv2 = d3; lv2.fgLevel = 2; OsdState lv1 = d3; lv1.fgLevel = 1;
                check(OsdStripMarks(FitOsdLine(OsdVideoRow(fo), one, wide)) == L"Video: output 3840\u00D72160" && OsdVideoRow(OsdFacts{}).empty()
                      && OsdChangeDir(fOff, d3, OsdWhy::None) == OsdDir::Up && OsdChangeDir(d3, fOff, OsdWhy::None) == OsdDir::Down
                      && OsdChangeDir(sA, sB, OsdWhy::None) == OsdDir::Up && OsdChangeDir(sB, sA, OsdWhy::None) == OsdDir::Down
                      && OsdChangeDir(lv2, lv1, OsdWhy::None) == OsdDir::Up && OsdChangeDir(lv1, lv2, OsdWhy::None) == OsdDir::Down,
                      L"P867 Video row without a source size; change direction: FG on / off, SR on / off, step-down level falling = up", OsdStripMarks(FitOsdLine(OsdVideoRow(fo), one, wide)));
                {   // P869 rows (own scope: the names below are taken further up)
                // P869 (orchestrator decision 1): the headline's 10 s warning counts late OR dropped frames
                check(OsdLate10s(1, 0, 0) && OsdLate10s(0, 1, 0) && OsdLate10s(0, 0, 1) && !OsdLate10s(0, 0, 0),
                      L"P869 headline 10 s warning: late alone, generated dropped alone, real dropped alone each turn it amber; none = fine", L"");
                // P869 (decision 2): HDR pass-through / HDR->SDR and peak nits in the Picture row; SDR->HDR stays in the headline only
                OsdFacts hp; hp.hdrIn = true; hp.hdrOut = true; hp.peakNits = 1000;
                OsdFacts hs; hs.hdrIn = true; OsdFacts ho; ho.hdrOut = true; OsdFacts hn = ho; hn.peakNits = 800;
                const std::wstring pr1 = OsdStripMarks(FitOsdLine(OsdPictureRow(L"live action", {}, OsdHdrText(hp)), one, wide));
                const std::wstring pr2 = OsdStripMarks(FitOsdLine(OsdPictureRow(L"live action", { L"checking the picture: live action" }, OsdHdrText(hp)), one, wide));
                check(OsdHdrText(hp) == L"HDR pass-through, peak 1000 nits" && OsdHdrText(hs) == L"HDR\u2192SDR" && OsdHdrText(ho).empty()
                      && OsdHdrText(hn) == L"peak 800 nits" && OsdHdrText(OsdFacts{}).empty()
                      && pr1 == L"Picture: live action \u00B7 HDR pass-through, peak 1000 nits" && pr2 == L"Picture: HDR pass-through, peak 1000 nits"
                      && OsdPictureRow(L"", {}, L"").empty() && OsdPictureRow(L"live action", { L"checking the picture: live action" }).empty(),
                      L"P869 Picture row: HDR pass-through + peak (verdict left out when Auto now says it), HDR->SDR, SDR->HDR not repeated, no row when empty", pr1 + L" | " + pr2);
                // P869 (decision 2): the decoder format in the Video row (Detailed)
                OsdFacts vf; vf.srcW = 1920; vf.srcH = 1080; vf.srcFps = 24.0; vf.cadence = L"24p"; vf.outW = 3840; vf.outH = 2160; vf.format = L"P010";
                const std::wstring vr = OsdStripMarks(FitOsdLine(OsdVideoRow(vf), one, wide));
                check(vr == L"Video: 1920\u00D71080 24.000 fps \u2192 3840\u00D72160 \u00B7 P010", L"P869 Video row ends with the decoder format", vr);
                // P869 Round B: the panel in linear light, x0.10 then the brightest channel capped at 3 % of the text white (mirror of the shader's OsdPanel)
                float pw[3] = { 1.0f, 1.0f, 1.0f }, pk[3] = { 0.0f, 0.0f, 0.0f }, pm2[3] = { 0.2f, 0.2f, 0.2f };
                const bool capW = OsdPanelSdr(pw), capK = OsdPanelSdr(pk), capM = OsdPanelSdr(pm2);
                const float capLin = 0.03f * std::pow(0.93f, 2.2f), midWant = std::pow(std::pow(0.2f, 2.2f) * 0.10f, 1.0f / 2.2f);
                check(kOsdPanelGain == 0.10f && kOsdPanelCapFrac == 0.03f && capW && !capK && !capM
                      && std::fabs(std::pow(pw[0], 2.2f) - capLin) < 1e-4f * capLin && pk[0] == 0.0f && std::fabs(pm2[1] - midWant) < 1e-5f
                      && std::fabs(OsdPanelPqNits(1000.0) - 6.09) < 1e-5 && std::fabs(OsdPanelPqNits(20.0) - 2.0) < 1e-5,   // float constants: 1e-5 tolerance
                      L"P869 panel: linear x0.10, capped at 3 % of the white (SDR white -> cap, mid grey x0.10 uncapped; PQ 1000 nits -> 6.09, 20 -> 2)",
                      std::format(L"white {:.4f} mid {:.4f} pq1000 {:.3f}", pw[0], pm2[1], OsdPanelPqNits(1000.0)));
                }
                {   // P871 rows
                // (1) the whole headline + Picture row for all 8 (source HDR, output HDR, setting): never SDR->HDR next to pass-through;
                // the headline says SDR->HDR exactly for an SDR source into an HDR output with the setting on (the filter's SetItm rule)
                bool okAll = true; std::wstring bad;
                for (int m = 0; m < 8; ++m) {
                    const bool sIn = m & 1, sOut = (m >> 1) & 1, set = (m >> 2) & 1;
                    OsdHeadIn hh; hh.st.hdr = OsdSdrToHdrOn(sIn, sOut, set); hh.srcFps = 24.0; hh.outFps = 72.0; hh.measuredFps = 72.0;
                    OsdFacts ff; ff.hdrIn = sIn; ff.hdrOut = sOut && (sIn || set); ff.sdrToHdr = hh.st.hdr;
                    const std::wstring head = OsdStripMarks(FitOsdLine(OsdHeadlineSegments(hh, nv), one, wide));
                    const std::wstring pic = OsdStripMarks(FitOsdLine(OsdPictureRow(L"live action", {}, OsdHdrText(ff)), one, wide));
                    const bool says = head.find(L"SDR\u2192HDR") != std::wstring::npos, pass = pic.find(L"pass-through") != std::wstring::npos;
                    const bool ok = !(says && pass) && says == (!sIn && sOut && set) && pass == (sIn && sOut);
                    if (!ok) { okAll = false; bad += std::format(L"[{}{}{}: {} | {}] ", int(sIn), int(sOut), int(set), head, pic); }
                }
                OsdFacts fc; fc.hdrIn = true; fc.hdrOut = true; fc.sdrToHdr = true;   // a caller passing both anyway: the Picture row stays quiet
                check(okAll && OsdHdrText(fc).empty(), L"P871 HDR words: all 8 source / output / setting cases, SDR->HDR only when it runs, never next to HDR pass-through", bad);
                // (3) the pitch split: atlas-px pitches (30 / 26 px at 1080p), rows from OsdRowAt, the gap below a cell = no line
                const float hp = OsdPitchAtlas(30.0f, 48.0f), rp = OsdPitchAtlas(26.0f, 48.0f), sc = 1080.0f * 0.022f / 48.0f;
                int r0 = -1, r1 = -1, r2 = -1, rg = -1; float y0 = -1, y1 = -1, y2 = -1, yg = -1;
                const bool in0 = OsdRowAt(10.0f, hp, rp, 48.0f, r0, y0), in1 = OsdRowAt(hp + 5.0f, hp, rp, 48.0f, r1, y1);
                const bool in2 = OsdRowAt(hp + rp + 1.0f, hp, rp, 48.0f, r2, y2), gap = OsdRowAt(hp - 1.0f, hp, rp, 48.0f, rg, yg);
                const OsdLayout l4 = OsdLayoutFor({ L"a", L"b", L"c", L"d" }, adv, 48.0f, 1920, 1080), l1 = OsdLayoutFor({ L"a" }, adv, 48.0f, 1920, 1080);
                const OsdLayout k4 = OsdLayoutFor({ L"a", L"b", L"c", L"d" }, adv, 48.0f, 3840, 2160);
                const float pad = 0.35f * 48.0f * sc, mg = 1080.0f * 0.015f;
                check(std::fabs(hp * sc - 30.0f) < 1e-3f && std::fabs(rp * sc - 26.0f) < 1e-3f && l4.style[0] == hp && l4.style[1] == rp && k4.style[0] == hp
                      && in0 && r0 == 0 && y0 == 10.0f && in1 && r1 == 1 && std::fabs(y1 - 5.0f) < 1e-4f && in2 && r2 == 2 && std::fabs(y2 - 1.0f) < 1e-3f
                      && !gap && rg == 0 && !OsdRowAt(-1.0f, hp, rp, 48.0f, rg, yg)
                      && std::fabs(l4.box[3] - (mg + 0.6f * pad + (hp + 2 * rp + 48.0f) * sc)) < 1e-3f && std::fabs(l1.box[3] - (mg + 0.6f * pad + 48.0f * sc)) < 1e-3f
                      && std::fabs((k4.box[3] - k4.box[1]) - 2.0f * (l4.box[3] - l4.box[1])) < 1e-2f,
                      L"P871 pitch split: headline 30 / rows 26 px at 1080p, rows by pitch, the gap under a cell is panel only, box = pitches + one cell, 4K = 2x",
                      std::format(L"hp {:.3f} rp {:.3f} box 4 lines {:.2f} px", hp, rp, l4.box[3] - l4.box[1]));
                // (2) rounded corners: radius 8 px at 1080p, 16 at 4K; the corner pixel outside, inset and edge midpoints inside
                const float bx[4] = { 16.2f, 16.2f, 400.0f, 120.0f };
                check(l4.style[2] == 8.0f && k4.style[2] == 16.0f && OsdCornerPx(1440) == 8.0f * 1440.0f / 1080.0f
                      && !OsdInRoundedBox(bx, 8.0f, 16.7f, 16.7f) && !OsdInRoundedBox(bx, 8.0f, 399.5f, 119.5f) && !OsdInRoundedBox(bx, 8.0f, 16.7f, 119.5f)
                      && OsdInRoundedBox(bx, 8.0f, 16.2f + 8.0f, 16.7f) && OsdInRoundedBox(bx, 8.0f, 16.7f, 16.2f + 8.0f) && OsdInRoundedBox(bx, 8.0f, 208.0f, 16.7f)
                      && OsdInRoundedBox(bx, 8.0f, 21.0f, 21.0f) && OsdInRoundedBox(bx, 8.0f, 200.0f, 70.0f) && !OsdInRoundedBox(bx, 8.0f, 400.5f, 70.0f)
                      && OsdInRoundedBox(bx, 0.0f, 16.7f, 16.7f),
                      L"P871 rounded panel: radius 8 px at 1080p / 16 at 4K; corner pixels outside (the picture), edges and inside in; radius 0 = square", L"");
                }
                {   // P873 rows
                // (1) the headline follows the OUTPUT FORMAT: Windows HDR on after the file opened (display HDR, format still SDR,
                // setting on, SDR source) -> the conversion is off (SetItm: c.hdr && hdrFmt && !InputHdr()) and nothing says SDR->HDR
                const bool late = OsdSdrToHdrOn(false, false, true), normal = OsdSdrToHdrOn(false, true, true);
                OsdHeadIn hl; hl.st.hdr = late; hl.srcFps = 24.0; hl.outFps = 72.0; hl.measuredFps = 72.0;
                OsdFacts fl; fl.hdrIn = false; fl.hdrOut = true; fl.sdrToHdr = late;   // the display IS HDR (the Picture row's own input)
                const std::wstring headL = OsdStripMarks(FitOsdLine(OsdHeadlineSegments(hl, nv), one, wide));
                const std::wstring picL = OsdStripMarks(FitOsdLine(OsdPictureRow(L"live action", {}, OsdHdrText(fl)), one, wide));
                OsdHeadIn hn = hl; hn.st.hdr = normal;
                const std::wstring headN = OsdStripMarks(FitOsdLine(OsdHeadlineSegments(hn, nv), one, wide));
                check(!late && normal && headL.find(L"SDR\u2192HDR") == std::wstring::npos && picL.find(L"SDR\u2192HDR") == std::wstring::npos
                      && headN.find(L"SDR\u2192HDR") != std::wstring::npos,
                      L"P873 SDR->HDR follows the output format: Windows HDR on after opening (format SDR) -> no SDR->HDR anywhere; format HDR -> SDR->HDR",
                      headL + L" | " + picL + L" | " + headN);
                // (2) the top-right corner: the same box mirrored (width, height, y, text offset, style), right edge one margin from w
                bool okC = true; std::wstring badC;
                for (unsigned hh2 : { 1080u, 2160u }) {
                    const unsigned ww2 = hh2 * 16 / 9;
                    const std::vector<std::wstring> ls = { L"abc", L"abcdef", L"x" };
                    const OsdLayout L0 = OsdLayoutFor(ls, adv, 48.0f, ww2, hh2), R0 = OsdLayoutFor(ls, adv, 48.0f, ww2, hh2, true);
                    const float mg2 = float(hh2) * 0.015f;
                    const bool ok = std::fabs(R0.box[2] - (float(ww2) - mg2)) < 1e-3f && std::fabs(R0.box[0] - (float(ww2) - L0.box[2])) < 1e-3f
                        && std::fabs((R0.box[2] - R0.box[0]) - (L0.box[2] - L0.box[0])) < 1e-3f && R0.box[1] == L0.box[1] && R0.box[3] == L0.box[3]
                        && std::fabs((R0.text[0] - R0.box[0]) - (L0.text[0] - L0.box[0])) < 1e-3f && R0.text[1] == L0.text[1] && R0.text[2] == L0.text[2]
                        && R0.text[3] == L0.text[3] && std::memcmp(R0.style, L0.style, sizeof(R0.style)) == 0 && R0.glyphs.size() == L0.glyphs.size()
                        && L0.box[0] == mg2;
                    if (!ok) { okC = false; badC += std::format(L"[{}p L {:.2f}-{:.2f} R {:.2f}-{:.2f}] ", hh2, L0.box[0], L0.box[2], R0.box[0], R0.box[2]); }
                }
                const OsdLayout R1 = OsdLayoutFor({ L"abc" }, adv, 48.0f, 1920, 1080, true), R4 = OsdLayoutFor({ L"abc" }, adv, 48.0f, 3840, 2160, true);
                check(okC && std::fabs((3840.0f - R4.box[0]) - 2.0f * (1920.0f - R1.box[0])) < 1e-2f && OsdLayoutFor({}, adv, 48.0f, 1920, 1080, true).box[2] == 0.0f,
                      L"P873 top-right corner: the top-left box mirrored at 1080p and 4K (same size, y, text offset, style), right edge = width - margin, 4K = 2x, no lines = no box", badC);
                // P878 (R1b-2): the graph block. Advance 20, cell 48; one 80-char line + 8 short ones (a Stats-like 9 rows).
                // Hand-computed px sizes: 1080p U 23.76 -> gap 6, A 95 high, C 14, D 10, B 119 wide, gutter round(170 x .495) = 84,
                // A wide round(792) - 84 - 6 - 119 = 583 (bins 47); 4K U 47.52 -> gap 12, A 190, C 29, D 19, B 238, gutter 168,
                // A 1584 - 168 - 12 - 238 = 1166 (bins 95). 4K is NOT 2x 1080p after snapping (C 14 / 29, D 10 / 19).
                // graphH 0 = the old layout exactly (the six layout rows above run with it) and no graph rects.
                bool okG = true; std::wstring badG;
                std::vector<std::wstring> gl = { std::wstring(80, L'a') };
                for (int k = 0; k < 8; ++k) gl.push_back(L"bb");
                struct GE { unsigned h; float gap, ah, ch, dh, bw, gut, aw; int bins; };
                // P907: A is fixed per output height (716 at 1080p, 1432 at 4K); the graph block (gutter + A + gap + B = 925 / 1850 px)
                // is wider than this 80-'a' text (792 / 1584 px), so the box widens to it and B ends at the box's right pad
                for (const GE e : { GE{ 1080u, 6, 95, 14, 10, 119, 84, 716, 47 }, GE{ 2160u, 12, 190, 29, 19, 238, 168, 1432, 95 } }) {
                    const unsigned ww = e.h * 16 / 9;
                    const float gh = OsdGraphBlockH(e.h), sc2 = float(e.h) * 0.022f / 48.0f, pd = 0.35f * 48.0f * sc2;
                    const OsdLayout L0 = OsdLayoutFor(gl, adv, 48.0f, ww, e.h), Lz = OsdLayoutFor(gl, adv, 48.0f, ww, e.h, false, 0.0f);
                    const OsdLayout LG = OsdLayoutFor(gl, adv, 48.0f, ww, e.h, false, gh), RG = OsdLayoutFor(gl, adv, 48.0f, ww, e.h, true, gh);
                    const float zero[4] = {};
                    bool ok = std::memcmp(L0.box, Lz.box, sizeof(L0.box)) == 0 && std::memcmp(L0.text, Lz.text, sizeof(L0.text)) == 0
                        && std::memcmp(L0.graph, zero, sizeof(zero)) == 0 && std::memcmp(L0.graphA, zero, sizeof(zero)) == 0 && L0.graphCols == 0 && L0.graphBins == 0;
                    for (const OsdLayout* p : { &LG, &RG }) {
                        const OsdLayout& G = *p;
                        const float* A = G.graphA; const float* B = G.graphB; const float* C = G.graphC; const float* D = G.graphD;
                        const float gTop = std::round(L0.box[3] - 0.3f * pd);
                        const float blk = e.gut + e.aw + e.gap + e.bw;   // P907: the box widens to the graph block
                        ok = ok && G.box[1] == L0.box[1] && std::fabs(G.box[3] - (L0.box[3] + gh)) < 1e-3f
                            && std::fabs((G.box[2] - G.box[0]) - (L0.box[2] - L0.box[0]) - (blk - L0.contentW)) < 1e-2f && G.contentW == blk
                            && std::memcmp(G.text + 1, L0.text + 1, 3 * sizeof(float)) == 0 && G.glyphs.size() == L0.glyphs.size()
                            && G.graph[1] == gTop && A[1] - gTop == e.gap && A[3] - A[1] == e.ah && A[2] - A[0] == e.aw && A[0] - G.graph[0] == e.gut
                            && G.graph[0] == std::round(G.text[0]) && B[0] - A[2] == e.gap && B[2] - B[0] == e.bw && B[1] == A[1] && B[3] == A[3]
                            && C[0] == A[0] && C[2] == A[2] && C[1] - A[3] == e.gap && C[3] - C[1] == e.ch && D[0] == A[0] && D[2] == A[2]
                            && D[1] - C[3] == e.gap && D[3] - D[1] == e.dh && G.graph[2] == B[2] && G.graph[3] == D[3] && D[3] <= G.box[3]
                            && std::fabs(B[2] - (G.box[2] - pd)) <= 1.0f && G.graphCols == int(e.aw) && G.graphBins == e.bins;
                        for (const float* r : { G.graph, A, B, C, D }) for (int j = 0; j < 4; ++j) ok = ok && r[j] == std::round(r[j]);
                    }
                    ok = ok && std::fabs(RG.box[2] - (float(ww) - float(e.h) * 0.015f)) < 1e-3f && LG.box[0] == L0.box[0];
                    if (!ok) { okG = false; badG += std::format(L"[{}p A {}x{} at {},{} B {} C {} D {} cols {} bins {} box {:.2f}-{:.2f}] ", e.h, LG.graphA[2] - LG.graphA[0],
                        LG.graphA[3] - LG.graphA[1], LG.graphA[0], LG.graphA[1], LG.graphB[2] - LG.graphB[0], LG.graphC[3] - LG.graphC[1], LG.graphD[3] - LG.graphD[1],
                        LG.graphCols, LG.graphBins, LG.box[1], LG.box[3]); }
                }
                // a narrow text block ("abc") widens the box so A keeps 8 U (190 px at 1080p), both corners; A = 3 U variant (graphH 4.75 U)
                const OsdLayout N0 = OsdLayoutFor({ L"abc" }, adv, 48.0f, 1920, 1080), NL = OsdLayoutFor({ L"abc" }, adv, 48.0f, 1920, 1080, false, OsdGraphBlockH(1080));
                const OsdLayout NR = OsdLayoutFor({ L"abc" }, adv, 48.0f, 1920, 1080, true, OsdGraphBlockH(1080)), N3 = OsdLayoutFor(gl, adv, 48.0f, 1920, 1080, false, OsdGraphBlockH(1080, 3.0f));
                const bool okN = NL.graphCols == 716 && NR.graphCols == 716 && std::fabs(NL.box[2] - (N0.box[2] + 925.0f - N0.contentW)) < 1e-2f && NL.box[0] == N0.box[0]
                    && std::fabs(NR.box[2] - (1920.0f - 16.2f)) < 1e-3f && std::fabs((NR.box[2] - NR.box[0]) - (NL.box[2] - NL.box[0])) < 1e-3f
                    && NR.graphA[3] - NR.graphA[1] == 95.0f && N3.graphA[3] - N3.graphA[1] == 71.0f && N3.graphBins == 35 && N3.graphCols == 716;
                check(okG && okN, L"P878 graph layout: graphH 0 = the old box and no graph; 1080p / 4K px sizes (P907: A 4 U x FIXED 716 / 1432 px, B 5 U, C .6 U, D .4 U, gaps .25 U), whole px, same sizes in both corners, cols = A px, bins = A px / 2; a narrower text widens the box to the graph block; A = 3 U variant",
                      badG + std::format(L"narrow cols {} / {} box {:.2f} vs {:.2f}; 3U A {} bins {}", NL.graphCols, NR.graphCols, NL.box[2], N0.box[2], N3.graphA[3] - N3.graphA[1], N3.graphBins));
                {   // P907: the Stats box width latch (OsdWidthLatch + OsdLayoutFor's minContentW, as OsdCbFillLive runs them)
                    OsdWidthLatch wl; const float gh1 = OsdGraphBlockH(1080);
                    auto step = [&](const std::wstring& t, uint32_t key, unsigned ow, unsigned oh) {
                        const OsdLayout l = OsdLayoutFor({ L"head", t }, adv, 48.0f, ow, oh, false, OsdGraphBlockH(oh), wl.Min(key, ow, oh));
                        wl.Keep(l.contentW); return l; };
                    const std::wstring sS = L"abc", sL(150, L'a'), sM(100, L'a');
                    const OsdLayout a1 = step(sS, 1, 1920, 1080), a2 = step(sL, 1, 1920, 1080), a3 = step(sS, 1, 1920, 1080), a4 = step(sM, 1, 1920, 1080);
                    const bool grows = a2.box[2] > a1.box[2] && a3.box[2] == a2.box[2] && a4.box[2] == a2.box[2] && a1.contentW == 925.0f;
                    const bool cols = a1.graphCols == 716 && a2.graphCols == 716 && a3.graphCols == 716 && a4.graphCols == 716
                        && std::memcmp(a1.graphA, a3.graphA, sizeof(a1.graphA)) == 0 && std::memcmp(a1.graphA, a2.graphA, sizeof(a1.graphA)) == 0;
                    const OsdLayout r1 = step(sS, 2, 1920, 1080);                 // a reset (new file / seek / resume / Basic -> Stats)
                    const OsdLayout s1 = step(sL, 2, 1920, 1080), s2 = step(sS, 2, 3840, 2160);   // an output size change
                    const bool resets = r1.box[2] == a1.box[2] && s1.box[2] == a2.box[2] && s2.contentW == 1850.0f && s2.graphCols == 1432;
                    const OsdLayout n0 = OsdLayoutFor({ L"head", sS }, adv, 48.0f, 1920, 1080), nz = OsdLayoutFor({ L"head", sS }, adv, 48.0f, 1920, 1080, false, 0.0f, 2000.0f);
                    const bool noGraph = std::memcmp(n0.box, nz.box, sizeof(n0.box)) == 0;   // graphH 0: the latch never touches the box
                    // portrait output: A clamped so the graph block fits the width guard (box right within the output)
                    const OsdLayout pt = OsdLayoutFor({ L"head", sS }, adv, 48.0f, 1080, 1920, false, OsdGraphBlockH(1920));
                    const bool portrait = pt.graphCols < 1273 && pt.box[2] <= 1080.0f && pt.graphCols >= int(std::round(8.0f * OsdGraphU(1920)));
                    (void)gh1;
                    check(grows && cols && resets && noGraph && portrait,
                          L"P907 box width latch: short -> long -> short -> medium Auto now texts: the box grows once and never shrinks; graph A 716 cols and the same rect throughout; a reset key or an output size change clears it (4K: block 1850, A 1432); graphH 0 ignores it; portrait A clamped to fit",
                          std::format(L"box {:.2f} {:.2f} {:.2f} {:.2f} cw1 {:.2f}; cols {} {} {} {}; reset {:.2f} size {:.2f}/{}; portrait cols {} right {:.2f}",
                                      a1.box[2], a2.box[2], a3.box[2], a4.box[2], a1.contentW, a1.graphCols, a2.graphCols, a3.graphCols, a4.graphCols,
                                      r1.box[2], s2.contentW, s2.graphCols, pt.graphCols, pt.box[2]));
                }
                // the setting: registry string TopRight / TopLeft, anything else = top-left (the default)
                Settings sd;
                check(sd.osdCorner == OsdCorner::TopLeft && ParseOsdCorner(L"TopRight") == OsdCorner::TopRight && ParseOsdCorner(L"topright") == OsdCorner::TopRight
                      && ParseOsdCorner(L"TopLeft") == OsdCorner::TopLeft && ParseOsdCorner(L"") == OsdCorner::TopLeft && ParseOsdCorner(L"Bottom") == OsdCorner::TopLeft
                      && ParseOsdCorner(OsdCornerStr(OsdCorner::TopRight)) == OsdCorner::TopRight && ParseOsdCorner(OsdCornerStr(OsdCorner::TopLeft)) == OsdCorner::TopLeft,
                      L"P873 corner setting: top-left default; TopRight / TopLeft round trip (any case); an unknown value = top-left", L"");
                }
                {   // P875 rows: the graph data model part 1 (PushMpcOsdGraph.h). QPC 1e7 / s; window [now - 4 s, now]; times in s.
                const double F = 1e7; const int64_t B = 1000000000;
                auto Q = [&](double t) { return B + int64_t(std::llround(t * F)); };
                auto Fr = [&](double t, uint32_t tgtUs, uint8_t fl = 0) { OsdFrameSample s; s.qpc = Q(t); s.targetUs = tgtUs; s.flags = fl; return s; };
                // (1) 240 fps on 240 columns (4 frames per column): 12.5 ms spikes in the first column, mid-column, ON a column
                // boundary (t = 2.0 -> column 120) and the last frame (t = 4.0 -> last column) each survive as the column max
                std::vector<OsdFrameSample> d;
                const std::vector<int> drop = { 0, -1, 299, 300, 478, 479, 958, 959 };   // the two frames before each spike
                for (int k = -24; k <= 960; ++k) if (std::find(drop.begin(), drop.end(), k) == drop.end()) d.push_back(Fr(k / 240.0, 4167));
                auto cd = OsdGraphColumns(OsdGraphPoints(d, Q(4.0), F, 4.0), 4.0, 240);
                std::vector<unsigned> tall; bool bandOk = true;
                for (unsigned i = 0; i < cd.size(); ++i) if (cd[i].maxMs > 10.0f) { tall.push_back(i); bandOk = bandOk && std::fabs(cd[i].maxMs - 12.5f) < 1e-3f && cd[i].minMs < 4.2f && cd[i].count >= 2; }
                const OsdGraphScale sd1 = OsdGraphScaleFor(cd, 4.167);
                check(tall == std::vector<unsigned>{ 0, 75, 120, 239 } && bandOk && sd1.mult == 3 && !sd1.clipped,
                      L"P875 spike survives 4:1 decimation: 12.5 ms in the first column, mid, on a column boundary and in the last column = column max, band min kept",
                      std::format(L"tall {} cols, scale {}x", tall.size(), sd1.mult));
                // (2) 24 fps on 640 columns (sparse): each frame a step at its exact sub-column position; empty columns hold the value
                std::vector<OsdFrameSample> s24;
                for (int k = -1; k <= 96; ++k) s24.push_back(Fr(k / 24.0 + (k == 50 ? 0.010 : 0.0), 41667));
                auto c24 = OsdGraphColumns(OsdGraphPoints(s24, Q(4.0), F, 4.0), 4.0, 640);
                bool stepOk = true; unsigned ones = 0;
                for (int k = 0; k <= 95; ++k) {
                    const double x = (Q(k / 24.0 + (k == 50 ? 0.010 : 0.0)) - B) / F * 160.0;
                    const OsdGraphColumn& kc = c24[unsigned(x)];
                    stepOk = stepOk && kc.count == 1 && std::fabs(kc.stepFrac - float(x - std::floor(x))) < 1e-4f;
                }
                for (auto& kc : c24) ones += kc.count == 1;
                const unsigned c50 = unsigned((Q(50 / 24.0 + 0.010) - B) / F * 160.0);
                check(stepOk && ones == 97 && c24[0].count == 1 && c24[0].stepFrac == 0.0f && c24[1].count == 0 && std::fabs(c24[1].heldMs - 41.667f) < 1e-2f
                      && std::fabs(c24[6].stepFrac - 0.6667f) < 1e-3f && std::fabs(c24[c50 + 1].heldMs - 51.667f) < 1e-2f && c24[c50 + 1].count == 0
                      && std::fabs(c24[c50].heldMs - 41.667f) < 1e-2f && !(c24[1].colFlags & kOsdColNoData),
                      L"P875 sparse steps: 24 fps on 640 columns, every frame a step at its exact sub-column position, empty columns hold the previous value",
                      std::format(L"{} one-sample columns, col 6 frac {:.4f}", ones, c24[6].stepFrac));
                // (3) scale: 72 fps (target 13.889 ms) with one 69.4 ms frame at t = 5.0: 2x before, 6x the moment it arrives,
                // still 6x at now = 8.999 (it is in the window), 2x at now = 9.001 (it has left)
                std::vector<OsdFrameSample> s72;
                for (int k = -72; k <= 72 * 11; ++k) if (k < 356 || k > 359) s72.push_back(Fr(k / 72.0, 13889));
                auto ScaleAt = [&](double now) { auto cc = OsdGraphColumns(OsdGraphPoints(s72, Q(now), F, 4.0), 4.0, 640); return OsdGraphScaleFor(cc, 13.889); };
                const OsdGraphScale a1 = ScaleAt(4.99), a2 = ScaleAt(5.0), a3 = ScaleAt(8.999), a4 = ScaleAt(9.001);
                check(a1.mult == 2.5f && a2.mult == 6 && a3.mult == 6 && a4.mult == 2.5f && std::fabs(a2.topMs - 83.334f) < 1e-2f && !a2.clipped,
                      L"P875 y scale (P876: default 2.5x): 2.5x target, grows to 6x the moment a 69 ms frame arrives, holds while it is in the 4 s window, back to 2.5x once it left",
                      std::format(L"{}x {}x {}x {}x", a1.mult, a2.mult, a3.mult, a4.mult));
                // (4) clip: a 208 ms stall at 72 fps is above 8x (111 ms): scale 8x; clipped = its column plus the columns its step
                // holds through until the next frame (2.2 columns later), value kept for the label, nothing else clipped
                std::vector<OsdFrameSample> st;
                for (int k = -72; k <= 288; ++k) if (k < 131 || k > 144) st.push_back(Fr(k / 72.0, 13889));
                auto cs = OsdGraphColumns(OsdGraphPoints(st, Q(4.0), F, 4.0), 4.0, 640);
                const OsdGraphScale sc = OsdGraphScaleFor(cs, 13.889);
                unsigned clipN = 0; for (auto& kc : cs) clipN += (kc.colFlags & kOsdColClip) != 0;
                check(sc.mult == 8 && sc.clipped && std::fabs(sc.clipMaxMs - 208.33f) < 1e-2f && sc.clipColumn == 322 && clipN == 3
                      && (cs[322].colFlags & kOsdColClip) && (cs[324].colFlags & kOsdColClip) && !(cs[325].colFlags & kOsdColClip),
                      L"P875 clip: a 208 ms stall above 8x target -> scale 8x, its step's columns clipped (322-324), its value kept for the top-edge label",
                      std::format(L"{}x clip {:.2f} ms col {} ({} cols)", sc.mult, sc.clipMaxMs, sc.clipColumn, clipN));
                // (5) ring wrap: 20000 writes into 8192 slots -> the newest 8191 in order with every field; base index cut; small ring edges
                static OsdFrameRing<8192> rg;
                for (uint32_t i = 0; i < 20000; ++i) { OsdFrameSample s; s.qpc = i; s.due = -int64_t(i); s.targetUs = i % 1000; s.kind = uint8_t(i % 3); s.flags = uint8_t(i % 16); s.fgLevel = uint8_t(i % 5);
                    s.presentQpc = int64_t(i) + 7; s.shownQpc = int64_t(i) * 3; s.timeSrc = uint8_t(i % 8); rg.Push(s); }
                const auto sn = rg.Snapshot();
                bool ringOk = sn.size() == 8191;
                for (size_t i = 0; ringOk && i < sn.size(); ++i) { const uint32_t v = uint32_t(20000 - 8191 + i);
                    ringOk = sn[i].qpc == v && sn[i].due == -int64_t(v) && sn[i].targetUs == v % 1000 && sn[i].kind == v % 3 && sn[i].flags == v % 16 && sn[i].fgLevel == v % 5
                        && sn[i].presentQpc == int64_t(v) + 7 && sn[i].shownQpc == int64_t(v) * 3 && sn[i].timeSrc == v % 8; }
                OsdFrameRing<16> r16; for (int i = 0; i < 15; ++i) r16.Push(Fr(i, 1));
                const size_t n15 = r16.Snapshot().size(); const int64_t f15 = r16.Snapshot()[0].qpc;
                r16.Push(Fr(15, 1));
                check(ringOk && rg.Snapshot(19990).size() == 10 && rg.Snapshot(19990)[0].qpc == 19990 && rg.Snapshot(25000).empty()
                      && n15 == 15 && f15 == Q(0) && r16.Snapshot().size() == 15 && r16.Snapshot()[0].qpc == Q(1),
                      L"P875 ring wrap: 20000 writes in 8192 slots -> newest 8191 in order, all fields; base cut; 16-slot ring keeps 15 at the boundary",
                      std::format(L"{} entries", sn.size()));
                // (6) empty / one frame / drops: no points, all columns no data, scale 2x, no target runs; a drop is a mark that never
                // breaks the delivered chain (interval 13.9 ms across it, not 5 ms)
                auto ce = OsdGraphColumns(OsdGraphPoints({}, Q(4.0), F, 4.0), 4.0, 640);
                const OsdGraphScale se = OsdGraphScaleFor(ce, 13.889);
                bool allNo = true; for (auto& kc : ce) allNo = allNo && (kc.colFlags & kOsdColNoData);
                const auto p1 = OsdGraphPoints({ Fr(3.0, 13889) }, Q(4.0), F, 4.0);
                const auto pd = OsdGraphPoints({ Fr(3.0, 13889), Fr(3.005, 13889, kOsdFlDropped), Fr(3.0 + 0.013889, 13889) }, Q(4.0), F, 4.0);
                check(allNo && se.mult == 2.5f && std::fabs(se.topMs - 34.7225f) < 1e-3f && !se.clipped && OsdGraphTargetRuns(ce).empty() && p1.empty()
                      && pd.size() == 2 && std::isnan(pd[0].ms) && (pd[0].flags & kOsdFlDropped) && std::fabs(pd[1].ms - 13.889) < 1e-3
                      && OsdGraphPoints({}, Q(4.0), 0.0, 4.0).empty() && OsdGraphColumns({}, 4.0, 0).empty(),
                      L"P875 empty / one frame / drops: no data columns, 2.5x scale, no target line; a drop is a mark and never breaks the interval chain",
                      std::format(L"{} points with a drop", pd.size()));
                {   // P879 carry-over: 24 fps at k / 24 + 20 ms on 640 columns (first in-window frame at 0.02 s = column 3.2). Without
                    // `enter` columns 0..2 are NoData (old behaviour); with it they hold the pre-window 41.667 ms (count 0) and column 3
                    // holds it in; the points (stats) are identical; one frame before the window = no interval = no enter (NoData kept)
                    std::vector<OsdFrameSample> sc;
                    for (int k = -3; k <= 95; ++k) sc.push_back(Fr(k / 24.0 + 0.02, 41667));
                    OsdGraphPoint en;
                    const auto pa = OsdGraphPoints(sc, Q(4.0), F, 4.0), pb = OsdGraphPoints(sc, Q(4.0), F, 4.0, OsdGraphTime::Handed, &en);
                    const auto ca = OsdGraphColumns(pa, 4.0, 640); auto cb = OsdGraphColumns(pb, 4.0, 640, &en);
                    bool okB = true;
                    for (int i = 0; i <= 2; ++i) okB = okB && !(cb[size_t(i)].colFlags & kOsdColNoData) && cb[size_t(i)].count == 0 && std::fabs(cb[size_t(i)].heldMs - 41.667f) < 1e-3f
                                                       && std::fabs(cb[size_t(i)].maxMs - 41.667f) < 1e-3f && std::fabs(cb[size_t(i)].targetMs - 41.667f) < 1e-3f;
                    std::vector<OsdFrameSample> s1 = { Fr(-0.02, 41667) };
                    for (int k = 0; k <= 95; ++k) s1.push_back(Fr(k / 24.0 + 0.02, 41667));
                    OsdGraphPoint e1;
                    const auto p1c = OsdGraphPoints(s1, Q(4.0), F, 4.0, OsdGraphTime::Handed, &e1);
                    const auto c1c = OsdGraphColumns(p1c, 4.0, 640, &e1);
                    check((ca[0].colFlags & kOsdColNoData) && (ca[2].colFlags & kOsdColNoData) && okB && cb[3].count == 1 && std::fabs(cb[3].heldMs - 41.667f) < 1e-3f
                          && std::fabs(en.ms - 41.667) < 1e-3 && pa.size() == pb.size() && pa.size() == 96 && std::isnan(e1.ms) && (c1c[0].colFlags & kOsdColNoData)
                          && OsdGraphScaleFor(cb, 41.667).mult == 2.5f,
                          L"P879 carry-over: the pre-window interval is held into the columns before the first in-window sample (not NoData); points unchanged; no pre-window interval = NoData as before",
                          std::format(L"enter {:.3f} ms, points {} / {}, col 3 count {}", en.ms, pa.size(), pb.size(), cb[3].count));
                }
                {   // P879 graph line (the CPU mirror of kHlsl OsdGraphLine), known answers: A 10 x 100 px at (100, 50), top 10 ms, 1080p (line
                    // 1.5 px, inset 1.25 px) -> y(5 ms) = 100 exactly. Flat 5 ms: coverage 1 on the line, 0.25 at 1 px off, 0 at 2 px off.
                    // Column 5: one sample 10 ms (top) at stepFrac 0.5 -> a riser at x 105.5 from y 51.25 to 100 (cov 1 at y 75 on it,
                    // 0 at x 102.5); amber (excess 5 ms at 240 Hz); column 9 NoData -> nothing; packing bits; graph off when top = 0.
                    std::vector<OsdGraphColumn> gc(10);
                    for (auto& k : gc) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 5.0f; k.targetMs = 5.0f; }
                    gc[5].count = 1; gc[5].minMs = gc[5].maxMs = gc[5].lastMs = gc[5].meanMs = 10.0f; gc[5].stepFrac = 0.5f; gc[5].excessMs = 5.0f;
                    gc[6].heldMs = 10.0f; gc[7].count = 3; gc[9].colFlags = kOsdColNoData;
                    const auto g3 = OsdGraphGpuCols(gc, OsdGraphStyles(gc, 240.0));
                    const float rA[4] = { 100, 50, 110, 150 };
                    const OsdGraphGeom gg = OsdGraphGeomFor(rA, 10.0f, 5.0f, 10, 1080), off = OsdGraphGeomFor(rA, 0.0f, 5.0f, 10, 1080);
                    bool a0 = false, a1 = false, a2 = false;
                    const float on = OsdGraphLine(gg, g3, 102.5f, 100.0f, a0), one = OsdGraphLine(gg, g3, 102.5f, 101.0f, a0), two = OsdGraphLine(gg, g3, 102.5f, 102.0f, a0);
                    const float rise = OsdGraphLine(gg, g3, 105.5f, 75.0f, a1), beside = OsdGraphLine(gg, g3, 102.5f, 75.0f, a2), nod = OsdGraphLine(gg, g3, 109.5f, 100.0f, a2);
                    const unsigned b5 = unsigned(g3[5].c1[3]), b7 = unsigned(g3[7].c1[3]), b9 = unsigned(g3[9].c1[3]), b0 = unsigned(g3[0].c1[3]);
                    check(std::fabs(OsdGraphY(gg, 5.0f) - 100.0f) < 1e-4f && std::fabs(OsdGraphY(gg, 10.0f) - 51.25f) < 1e-4f && std::fabs(OsdGraphY(gg, 0.0f) - 148.75f) < 1e-4f
                          && std::fabs(on - 1.0f) < 1e-5f && std::fabs(one - 0.25f) < 1e-5f && two == 0.0f && std::fabs(rise - 1.0f) < 1e-5f && a1 && !a0 && beside == 0.0f && std::fabs(nod - 0.75f) < 1e-5f
                          && b0 == kOsdGpuData && b5 == (kOsdGpuData | kOsdGpuOne | kOsdGpuAmber) && b7 == (kOsdGpuData | kOsdGpuOne | kOsdGpuTwo) && b9 == 0u
                          && g3[5].c1[0] == 0.5f && g3[0].c1[0] == 0.0f && gg.scale[3] == 1.0f && off.scale[3] == 0.0f && std::fabs(gg.style[0] - 1.5f) < 1e-6f
                          && std::fabs(OsdGraphGeomFor(rA, 10.0f, 5.0f, 10, 2160).style[0] - 3.0f) < 1e-6f,
                          L"P879 graph line (CPU mirror of the shader): y mapping with the inset, analytic AA coverage 1 / 0.25 / 0, the riser keeps a one-sample spike, amber per column, NoData draws nothing (x 109.5 gets only column 8's 0.5 px AA end = 0.75), t3 packing bits, line 1.5 px at 1080p / 3 px at 4K",
                          std::format(L"cov on {:.4f} 1px {:.4f} 2px {:.4f} riser {:.4f} beside {:.4f} nodata {:.4f}, bits {} {} {} {}", on, one, two, rise, beside, nod, b0, b5, b7, b9));
                }
                {   // P890 connected line (column-owned segment), geometry of the P879 row (top 10, 1080p, hw 0.75, y(5) = 100).
                    // (a) column 3 count 1 held 5 -> last 5.2 (y 98.05): segment (103, 100) -> (104, 98.05); at (103.5, 100.025) the
                    // capsule distance gives 1.25 - 0.4563 = 0.7937 (column 2's end cap 0.7494, column 4 starts at 98.05 -> 0); the
                    // step line gave 1 there. (b) column 3 dense count 3 (min 4 / max 6 / mean 5 / last 6), column 4 count 0 holding 6:
                    // column 4 starts at column 3's MEAN (y 100) and ends at 6 (y 90.25): (104.5, 95.125) covered 1 (step line: 0).
                    const float rA[4] = { 100, 50, 110, 150 };
                    const OsdGraphGeom gg = OsdGraphGeomFor(rA, 10.0f, 5.0f, 10, 1080);
                    std::vector<OsdGraphColumn> ga(10), gb(10);
                    for (auto& k : ga) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 5.0f; k.targetMs = 5.0f; }
                    for (auto& k : gb) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 5.0f; k.targetMs = 5.0f; }
                    ga[3].count = 1; ga[3].minMs = ga[3].maxMs = ga[3].lastMs = ga[3].meanMs = 5.2f; ga[3].stepFrac = 0.5f;
                    for (int i = 4; i < 10; ++i) ga[size_t(i)].heldMs = ga[size_t(i)].minMs = ga[size_t(i)].maxMs = ga[size_t(i)].lastMs = ga[size_t(i)].meanMs = 5.2f;
                    gb[3].count = 3; gb[3].minMs = 4.0f; gb[3].maxMs = 6.0f; gb[3].meanMs = 5.0f; gb[3].lastMs = 6.0f; gb[3].stepFrac = 0.2f;
                    for (int i = 4; i < 10; ++i) gb[size_t(i)].heldMs = gb[size_t(i)].minMs = gb[size_t(i)].maxMs = gb[size_t(i)].lastMs = gb[size_t(i)].meanMs = 6.0f;
                    const auto ta = OsdGraphGpuCols(ga, OsdGraphStyles(ga, 240.0)), tb = OsdGraphGpuCols(gb, OsdGraphStyles(gb, 240.0));
                    const float ya = OsdGraphY(gg, 5.2f), ax = 1.0f, ay = ya - 100.0f, px = 0.5f, py = 0.025f;
                    const float tt = OsdSat((px * ax + py * ay) / (ax * ax + ay * ay)), dd = std::sqrt((px - ax * tt) * (px - ax * tt) + (py - ay * tt) * (py - ay * tt));
                    const float expA = OsdSat(0.75f + 0.5f - dd);
                    bool am = false;
                    const float cA = OsdGraphLine(gg, ta, 103.5f, 100.025f, am);
                    const float yb = (OsdGraphY(gg, 5.0f) + OsdGraphY(gg, 6.0f)) * 0.5f, cB = OsdGraphLine(gg, tb, 104.5f, yb, am);
                    check(std::fabs(ya - 98.05f) < 1e-4f && std::fabs(cA - expA) < 1e-5f && std::fabs(expA - 0.7937f) < 1e-3f && std::fabs(cB - 1.0f) < 1e-5f && std::fabs(yb - 95.125f) < 1e-4f,
                          L"P890 connected line (CPU mirror of the shader): a column-owned AA segment from held (or the dense previous column's mean) to last / mean; no mean-to-last gap after a dense column",
                          std::format(L"cov a {:.4f} (expected {:.4f}), b {:.4f} at y {:.3f}", cA, expA, cB, yb));
                }
                {   // P894 route 2 (line through the column-edge values), 10 columns over 10 s (x = t). (a) samples (0.75, 10) (1.75, 20)
                    // (3.0, 30), targets = values: edge 1 sits 25 % from 10 to 20 -> 12.5; edge 2 at 0.25 / 1.25 from 20 to 30 -> 22; edge 3
                    // exactly on the sample -> 30; after the last sample: held 30. t3: column 1 start 12.5, end 22. Line: column 0 runs
                    // 10 -> 12.5, so (100.5, y(11.25)) is covered 1 (HEAD's flat 10 -> 10 run is 3 px away there: 0).
                    // (b) amber spike (1.75, 40, target 10) at 240 Hz between 10 ms samples: column 0 holds 10 (next sample amber), column 1
                    // ends at the apex 40, column 2 (held amber) ends at its last 10 and starts at 40: the P890 spike geometry.
                    auto Pq = [](double t, double ms, double tgt) { OsdGraphPoint p; p.t = t; p.ms = ms; p.targetMs = tgt; return p; };
                    const auto ka = OsdGraphColumns({ Pq(0.75, 10, 10), Pq(1.75, 20, 20), Pq(3.0, 30, 30) }, 10.0, 10);
                    const auto ta = OsdGraphGpuCols(ka, OsdGraphStyles(ka, 240.0));
                    const auto kb = OsdGraphColumns({ Pq(0.75, 10, 10), Pq(1.75, 40, 10), Pq(2.5, 10, 10), Pq(4.2, 10, 10) }, 10.0, 10);
                    const auto tb = OsdGraphGpuCols(kb, OsdGraphStyles(kb, 240.0));
                    const float rA[4] = { 100, 50, 110, 150 };
                    const OsdGraphGeom gg = OsdGraphGeomFor(rA, 40.0f, 10.0f, 10, 1080);
                    bool am = false;
                    const float cNew = OsdGraphLine(gg, ta, 100.5f, OsdGraphY(gg, 11.25f), am);
                    auto nr = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
                    const bool okA = nr(ka[0].endMs, 12.5f) && nr(ka[1].endMs, 22.0f) && nr(ka[2].endMs, 30.0f) && nr(ka[3].endMs, 30.0f) && nr(ka[9].endMs, 30.0f)
                                     && nr(ta[0].c0[3], 12.5f) && nr(ta[1].c0[0], 12.5f) && nr(ta[1].c0[3], 22.0f) && nr(ta[2].c0[0], 22.0f) && nr(cNew, 1.0f);
                    const bool okB = nr(tb[0].c0[3], 10.0f) && nr(tb[1].c0[0], 10.0f) && nr(tb[1].c0[3], 40.0f) && nr(tb[2].c0[0], 40.0f) && nr(tb[2].c0[3], 10.0f)
                                     && nr(kb[1].endMs, 30.0f);
                    check(okA && okB,
                          L"P894 route 2 known answers: column end = value at the column edge, linear between the samples around it (12.5 at 25 % from 10 to 20, 22, a sample on the edge, held after the last); t3 start = previous end; the line passes the interpolated value; amber zone keeps the step (hold before, apex, held-amber fall)",
                          std::format(L"ends {} {} {} {} | t3 {} {} {} {} cov {:.4f} | amber {} {} {} {} {} (raw end {})", ka[0].endMs, ka[1].endMs, ka[2].endMs, ka[3].endMs,
                                      ta[0].c0[3], ta[1].c0[0], ta[1].c0[3], ta[2].c0[0], cNew, tb[0].c0[3], tb[1].c0[0], tb[1].c0[3], tb[2].c0[0], tb[2].c0[3], kb[1].endMs));
                }
                {   // P894 route 2 property row on real OsdGraphColumns output: 400 columns over 10 s, jittered ~33 fps (some columns dense,
                    // some empty), a 0.5 s gap (count-0 run), an amber 40 ms spike, a dense amber column. For every pair of adjacent data
                    // columns the segment start == the previous end (exact, through OsdGraphSegY); every t3 float finite; outside the amber
                    // zone each end lies between the two samples around the column edge; inside it each end == lastMs.
                    std::vector<OsdGraphPoint> pp; double t = 0.01; int n = 0;
                    while (t < 9.99) {
                        OsdGraphPoint p; p.t = t; p.ms = 10.0 + 0.8 * std::sin(0.7 * n); p.targetMs = 10.0;   // +-0.8 ms: under the 240 Hz amber margin (1.04 ms)
                        if (n == 150) p.ms = 40.0;
                        if (!(t > 3.0 && t < 3.5)) pp.push_back(p);
                        if (n == 200) { OsdGraphPoint q = p; q.t = t + 0.002; q.ms = 30.0; pp.push_back(q); }
                        t += 0.03 + 0.01 * std::sin(1.3 * n); ++n;
                    }
                    const unsigned NC = 400;
                    const auto kc = OsdGraphColumns(pp, 10.0, NC);
                    const auto st = OsdGraphStyles(kc, 240.0);
                    const auto tc = OsdGraphGpuCols(kc, st);
                    const float rB[4] = { 0, 0, 400, 100 };
                    const OsdGraphGeom gb = OsdGraphGeomFor(rB, 50.0f, 10.0f, NC, 1080);
                    bool finite = true, joined = true, inBr = true, inZone = true; int nZone = 0, nInterp = 0, nDense = 0, nDenseAmber = 0, nEmpty = 0;
                    for (const auto& gcol : tc) for (int q = 0; q < 4; ++q) finite = finite && std::isfinite(gcol.c0[q]) && std::isfinite(gcol.c1[q]);
                    std::vector<int> nextAm(NC, 0); bool nxt = false;
                    for (int i = int(NC) - 1; i >= 0; --i) { nextAm[size_t(i)] = nxt ? 1 : 0; if (kc[size_t(i)].count) nxt = st[size_t(i)].amber; }
                    for (unsigned i = 0; i < NC; ++i) {
                        const unsigned bb = unsigned(tc[i].c1[3]);
                        if ((bb & kOsdGpuData) == 0u) continue;
                        nDense += kc[i].count >= 2; nDenseAmber += kc[i].count >= 2 && st[i].amber; nEmpty += kc[i].count == 0;
                        if (i > 0 && (unsigned(tc[i - 1].c1[3]) & kOsdGpuData) != 0u) {
                            float s0 = 0, e0 = 0, s1 = 0, e1 = 0;
                            OsdGraphSegY(gb, tc, int(i) - 1, s0, e0); OsdGraphSegY(gb, tc, int(i), s1, e1);
                            joined = joined && s1 == e0;
                        }
                        const float e = tc[i].c0[3];
                        if (st[i].amber || st[i].heldAmber || nextAm[i]) { ++nZone; inZone = inZone && e == kc[i].lastMs; continue; }
                        const double edge = (i + 1.0) * 10.0 / NC; double va = NAN, vb = NAN;
                        for (const auto& p : pp) { if (p.t <= edge) va = p.ms; else { vb = p.ms; break; } }
                        if (std::isnan(vb)) vb = va;
                        ++nInterp; inBr = inBr && e >= float(std::min(va, vb)) - 1e-4f && e <= float(std::max(va, vb)) + 1e-4f;
                    }
                    check(finite && joined && inBr && inZone && nZone >= 3 && nInterp > 300 && nDense > 10 && nDenseAmber >= 1 && nEmpty > 10,
                          L"P894 route 2 properties on real column output: connected (start == previous end, exact), all t3 values finite, interpolated ends bracketed by their samples, amber-zone ends == last (spike shape kept)",
                          std::format(L"finite {} joined {} bracket {} zone {} | zone cols {} interp {} dense {} dense amber {} empty {}", finite, joined, inBr, inZone, nZone, nInterp, nDense, nDenseAmber, nEmpty));
                }
                {   // P884 graph draw (CPU mirror of kHlsl OsdGraphDraw), known answers on a flat 0.2 background: A 10 x 100 px at (100, 50),
                    // 1080p (inset 1.25). Top 10 / target 5, flat 5 ms (line y 100): column 4 = a 10 ms amber spike (step 0.5), column 5 holds
                    // it (held excess 5 -> bit 256) and steps back at 0.5: its down-riser (105.5, 75) is AMBER (P879 drew it white), the run
                    // after it (106.5, 100) white. Fill 18 % linear below the line (102.5, 130.5), nothing above (102.5, 70.5); column 7 dense
                    // min 2 / max 8 / mean 5: band 30 % linear at (107.5, 80.5) and no line there (the mean leads). Top 20 / target 5 / flat
                    // 2 ms: dashed target row 124.5 (on at x 100.5, off at 104.5), 2x row 100.5 + 3x row 75.5 at 30 %; top 15: no 3x (3x = top).
                    // OsdGraphColumns sets heldExcessMs from the held sample (10 ms at 4.5 s -> columns 5..7 hold excess 5, column 8 not).
                    std::vector<OsdGraphColumn> gc(10);
                    for (auto& k : gc) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 5.0f; k.targetMs = 5.0f; }
                    gc[4].count = 1; gc[4].minMs = gc[4].maxMs = gc[4].lastMs = gc[4].meanMs = 10.0f; gc[4].stepFrac = 0.5f; gc[4].excessMs = 5.0f;
                    gc[5].count = 1; gc[5].heldMs = 10.0f; gc[5].heldExcessMs = 5.0f; gc[5].stepFrac = 0.5f;
                    gc[7].count = 3; gc[7].minMs = 2.0f; gc[7].maxMs = 8.0f;
                    const auto g3 = OsdGraphGpuCols(gc, OsdGraphStyles(gc, 240.0));
                    const float rA[4] = { 100, 50, 110, 150 };
                    const OsdGraphGeom gg = OsdGraphGeomFor(rA, 10.0f, 5.0f, 10, 1080);
                    auto at = [](const OsdGraphGeom& g, const std::vector<OsdGraphGpuCol>& t, float x, float y) { float c[3] = { 0.2f, 0.2f, 0.2f }; OsdGraphDraw(g, t, kOsdPalette, x, y, c); return c[0]; };
                    auto mixL = [](float bg, float ink, float a) { return std::pow(std::pow(bg, 2.2f) + (std::pow(ink, 2.2f) - std::pow(bg, 2.2f)) * a, 1.0f / 2.2f); };
                    bool aDown = false, aRun = true, aBand = true;
                    const float cDown = OsdGraphLine(gg, g3, 105.5f, 75.0f, aDown), cRun = OsdGraphLine(gg, g3, 106.5f, 100.0f, aRun), cBand = OsdGraphLine(gg, g3, 107.5f, 80.5f, aBand);
                    // P886: fill = 3 % x r^2, r = (150 - 130.5) / (150 - 100) = 0.39 at (102.5, 130.5)
                    const float fillB = at(gg, g3, 102.5f, 130.5f), fillE = mixL(0.2f, kOsdPalette[0][0], 0.03f * 0.39f * 0.39f), above = at(gg, g3, 102.5f, 70.5f);
                    // P888: the amber spike column 4 right of its step (104.5, 130.5): the same fill as its neighbour (one reference = the
                    // target's y 100, text colour); P886 gave r = 19.5 / 98.75 there (own line 51.25) = the darker stripe
                    const float fillS = at(gg, g3, 104.5f, 130.5f);
                    const float band = at(gg, g3, 107.5f, 80.5f), bandE = mixL(0.2f, kOsdPalette[0][0], 0.3f);
                    std::vector<OsdGraphColumn> gt(10);
                    for (auto& k : gt) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 2.0f; k.targetMs = 5.0f; }
                    const auto t3t = OsdGraphGpuCols(gt, OsdGraphStyles(gt, 240.0));
                    const OsdGraphGeom g20 = OsdGraphGeomFor(rA, 20.0f, 5.0f, 10, 1080), g15 = OsdGraphGeomFor(rA, 15.0f, 5.0f, 10, 1080);
                    const float dim = kOsdPalette[1][0];
                    const float tOn = at(g20, t3t, 100.5f, 124.5f), tOff = at(g20, t3t, 104.5f, 124.5f), x2 = at(g20, t3t, 100.5f, 100.5f), x3 = at(g20, t3t, 100.5f, 75.5f), n3 = at(g15, t3t, 100.5f, 51.5f);
                    // P886: target on the line's own y 124.375 (unsnapped: coverage 0.875 at row 124.5); a flat line ON the target hides it
                    // (row 123.5: line coverage 0.375, target 0.125 - 2 x 0.375 -> 0, so the pixel is the line alone); top 10.1: 2x (row 52.5)
                    // lies 1.25 px under the top value's y 51.25 -> skipped (< 2 px).
                    std::vector<OsdGraphColumn> gl(10);
                    for (auto& k : gl) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 5.0f; k.targetMs = 5.0f; }
                    const auto t3l = OsdGraphGpuCols(gl, OsdGraphStyles(gl, 240.0));
                    const OsdGraphGeom g101 = OsdGraphGeomFor(rA, 10.1f, 5.0f, 10, 1080);
                    const float onT = at(g20, t3l, 100.5f, 123.5f), onTE = 0.2f + (kOsdPalette[0][0] - 0.2f) * 0.375f, n2 = at(g101, t3t, 100.5f, 52.5f);
                    std::vector<OsdGraphPoint> hp(3);
                    hp[0].t = 0.5; hp[0].ms = 5.0; hp[0].targetMs = 5.0; hp[1].t = 4.5; hp[1].ms = 10.0; hp[1].targetMs = 5.0; hp[2].t = 7.5; hp[2].ms = 5.0; hp[2].targetMs = 5.0;
                    const auto hc = OsdGraphColumns(hp, 10.0, 10);
                    const unsigned b5 = unsigned(g3[5].c1[3]), b6 = unsigned(g3[6].c1[3]), b7 = unsigned(g3[7].c1[3]);
                    check(std::fabs(cDown - 1.0f) < 1e-5f && aDown && std::fabs(cRun - 1.0f) < 1e-5f && !aRun && cBand == 0.0f
                          && std::fabs(fillB - fillE) < 1e-5f && std::fabs(fillS - fillE) < 1e-5f && above == 0.2f && std::fabs(band - bandE) < 1e-5f
                          && std::fabs(tOn - (0.2f + (dim - 0.2f) * 0.85f * 0.875f)) < 1e-5f && tOff == 0.2f && std::fabs(x2 - (0.2f + (dim - 0.2f) * 0.3f)) < 1e-5f
                          && std::fabs(x3 - (0.2f + (dim - 0.2f) * 0.3f)) < 1e-5f && n3 == 0.2f && std::fabs(onT - onTE) < 1e-5f && n2 == 0.2f
                          && (b5 & kOsdGpuHeldAmber) != 0u && (b6 & kOsdGpuHeldAmber) == 0u && b7 == (kOsdGpuData | kOsdGpuOne | kOsdGpuTwo)
                          && hc[5].heldExcessMs == 5.0f && hc[7].heldExcessMs == 5.0f && hc[8].heldExcessMs == 0.0f && std::fabs(gg.style[2] - 1.0f) < 1e-6f,
                          L"P884 graph draw (CPU mirror of the shader): the down-riser after an amber spike is amber (no white edge), the run after it white; fill (P886: 3 % x r^2 gradient; P888: one depth reference, a spike column's fill = its neighbours') and band 30 % in linear light; a dense column draws the mean, not its min..max riser; dashed target on / off on the line's own y, hidden where the line lies on it, faint 2x / 3x at 30 %, none within 2 px of the top; held excess carried by OsdGraphColumns + bit 256",
                          std::format(L"down {:.4f} {} run {:.4f} {} bandLine {:.4f}, fill {:.5f} vs {:.5f}, above {:.5f}, band {:.5f} vs {:.5f}, target on {:.5f} off {:.5f}, 2x {:.5f} 3x {:.5f} none {:.5f}, line on target {:.5f} vs {:.5f}, 2x near top {:.5f}, bits {} {} {}, held ex {} {} {}",
                                      cDown, aDown, cRun, aRun, cBand, fillB, fillE, above, band, bandE, tOn, tOff, x2, x3, n3, onT, onTE, n2, b5, b6, b7, hc[5].heldExcessMs, hc[7].heldExcessMs, hc[8].heldExcessMs));
                }
                {   // P896 fixed grid + enter pin. (a) shift = ceil(u) - u: 0 at now 1.04e9 QPC (1e7 Hz, 4 s) for 1432 / 716 columns,
                    // ~0.7 at +0.3 column. (b) known answer, 10 columns over 10 s: enter at t = -0.5 (10 ms), first sample t = 1.5 (30 ms):
                    // column 0 start = 15 (at x = 0), end = 25 (at x = 1), packed START 15 / END 25 (no pin at x = 0 -> would be 10).
                    // (c) CPU translation: the same 72 fps frames at now + 0.3 / 0.6 / 1.3 columns (640 cols): interior columns equal
                    // after shifting by the change of ceil(u) (count exact, values 1e-4).
                    const double s0a = OsdGraphGridShift(1040000000, 1e7, 4.0, 1432), s0b = OsdGraphGridShift(1040000000, 1e7, 4.0, 716);
                    const double s03 = OsdGraphGridShift(1040000000 + std::llround(0.3 * 4e7 / 1432.0), 1e7, 4.0, 1432);
                    OsdGraphPoint ep; ep.t = -0.5; ep.ms = 10.0; ep.targetMs = 10.0;
                    OsdGraphPoint fp; fp.t = 1.5; fp.ms = 30.0; fp.targetMs = 30.0;
                    const auto pc = OsdGraphColumns({ fp }, 10.0, 10, &ep);
                    const auto pg = OsdGraphGpuCols(pc, OsdGraphStyles(pc, 240.0));
                    const bool pinOk = std::fabs(pc[0].startMs - 15.0f) < 1e-4f && std::fabs(pc[0].endMs - 25.0f) < 1e-4f && std::fabs(pg[0].c0[0] - 15.0f) < 1e-4f
                                       && std::fabs(pg[0].c0[3] - 25.0f) < 1e-4f && std::fabs(pc[1].startMs - 25.0f) < 1e-4f && std::fabs(pc[1].endMs - 30.0f) < 1e-4f;
                    std::vector<OsdFrameSample> sv;
                    for (int k = -8; k <= 300; ++k) sv.push_back(Fr(k / 72.0 + 0.0001 * std::sin(k * 2.39996), 13889));
                    const unsigned NC = 640; const double dtc = 4.0 / NC;
                    auto At = [&](double off, double& ku) {
                        const int64_t nq = Q(4.0 + off * dtc);
                        ku = std::ceil(double(nq) * NC / (4.0 * F));
                        OsdGraphPoint en; const auto pp = OsdGraphPoints(sv, nq, F, 4.0, OsdGraphTime::Handed, &en);
                        OsdGraphGrid gr; gr.nowQpc = nq; gr.qpcFreq = F;
                        return OsdGraphColumns(pp, 4.0, NC, &en, &gr); };
                    double ka = 0, kb = 0, kc = 0;
                    const auto ca3 = At(0.3, ka), cb6 = At(0.6, kb), cc13 = At(1.3, kc);
                    auto Same = [&](const std::vector<OsdGraphColumn>& x, double kx, int& bad) {
                        const int d = int(kx - ka); float mx = 0.0f;
                        for (int i = 13; i < int(NC) - 9; ++i) {
                            const OsdGraphColumn &p = ca3[size_t(i)], &q = x[size_t(i - d)];
                            if (p.count != q.count) { ++bad; continue; }
                            mx = std::max({ mx, std::fabs(p.endMs - q.endMs), std::fabs(p.startMs - q.startMs), std::fabs(p.lastMs - q.lastMs), std::fabs(p.heldMs - q.heldMs) });
                        }
                        return mx; };
                    int badB = 0, badC = 0;
                    const float mB = Same(cb6, kb, badB), mC = Same(cc13, kc, badC);
                    check(s0a == 0.0 && s0b == 0.0 && std::fabs(s03 - 0.7) < 0.01 && pinOk && badB == 0 && badC == 0 && mB < 1e-4f && mC < 1e-4f && kc - ka == 1.0,
                          L"P896 fixed grid: shift 0 at the default now (1432 / 716 cols), ~0.7 at +0.3 column; enter at its true x (column 0 starts at the interpolated 15, not the pinned 10); the same frames at now +0.3 / +0.6 / +1.3 columns give identical interior columns, shifted by whole columns",
                          std::format(L"shift {:.6f} {:.6f} {:.4f}, col0 start {:.3f} end {:.3f} packed {:.3f} / {:.3f}, ceil(u) steps {} {}, bad {} {}, max diff {:.6f} {:.6f}",
                                      s0a, s0b, s03, pc[0].startMs, pc[0].endMs, pg[0].c0[0], pg[0].c0[3], kb - ka, kc - ka, badB, badC, mB, mC));
                }
                {   // P897 absolute integer column index, known answer at a realistic uptime (QPC 1e13 at 1e7 Hz = 11.6 days), 1432 cols
                    // over 4 s: absolute column edge n x 4e7 / 1432 is an integer QPC for n = 179 m, so q = 1e13 lies EXACTLY on edge
                    // n = 358,000,000. Samples at q - 1 / q / q + 1 over 4000 nows (q + 1 s .. + ~1.4 s, odd step): the grid column
                    // (index + origin) must be n - 1 / n / n in every frame; P896's formula (window-relative x minus the shift) is counted too.
                    const double F7 = 1e7; const unsigned NC = 1432; const int64_t qe = 10000000000000LL, nE = 358000000LL;
                    int hopNew = 0, hopOld = 0, seen = 0;
                    for (int s = 0; s < 4000; ++s) {
                        const int64_t nq = qe + 10000000 + int64_t(s) * 997;
                        const int64_t org = int64_t(std::ceil(OsdGraphAbsCol(nq, F7, 4.0, NC))) - int64_t(NC);
                        const double start = double(nq) - 4.0 * F7, sh = OsdGraphGridShift(nq, F7, 4.0, NC);
                        OsdGraphGrid gr; gr.nowQpc = nq; gr.qpcFreq = F7;
                        for (int d = -1; d <= 1; ++d) {
                            OsdGraphPoint p; p.q = qe + d; p.t = (double(p.q) - start) / F7; p.ms = 10.0; p.targetMs = 10.0;
                            const int64_t want = d < 0 ? nE - 1 : nE;
                            const auto cc = OsdGraphColumns({ p }, 4.0, NC, nullptr, &gr);
                            int64_t got = -1;
                            for (unsigned i = 0; i < NC; ++i) if (cc[i].count == 1) got = int64_t(i) + org;
                            if (got != want) ++hopNew;
                            const double xo = p.t * NC / 4.0 - sh;   // P896 formula
                            if (xo >= 0.0 && int64_t(std::floor(xo)) + org != want) ++hopOld;
                            ++seen;
                        }
                    }
                    check(hopNew == 0 && seen == 12000,
                          L"P897 absolute column index: a sample exactly on an absolute column edge (and one QPC tick either side) lands in the same grid column in all 4000 frames at QPC 1e13",
                          std::format(L"samples {}, column hops new {} (P896 window-relative formula: {})", seen, hopNew, hopOld));
                }
                {   // P898 solid spike fill (CPU mirror of kHlsl OsdGraphLineWA), 4K line (3 px, hw 1.5), A 0..200 x 0..400, top 100, target 13.9.
                    // Per amber column k at its pixel centre: every px centre from the line y + 1 down to base + hw - 0.5 has amber
                    // coverage >= 0.999 (solid, foot closed), and none from base + hw + 1 down (no overshoot). base = the pre-spike line.
                    // (1) real path (OsdGraphColumns -> Styles -> GpuCols): flat 5 ms (line BELOW the target), one 60 ms value, one sample per column: base = Y(5).
                    // (2) hand t3: 5 ms up to column 9, then an amber 30 ms run to the end: column 40 (30 back) base = Y(5); column 100
                    //     (90 back, past the 64-column walk) falls back to the target: base = Y(13.9).
                    const float rS[4] = { 0, 0, 200, 400 };
                    const OsdGraphGeom gs = OsdGraphGeomFor(rS, 100.0f, 13.9f, 200, 2160);
                    const float hwS = gs.style[0] * 0.5f;
                    auto solidCol = [&](const std::vector<OsdGraphGpuCol>& t3, int k, float yb, int& bad, int& nIn, int& nOut) {
                        float yS = 0.0f, yE = 0.0f; OsdGraphSegY(gs, t3, k, yS, yE);
                        const float px = float(k) + 0.5f, yf = yS + (yE - yS) * 0.5f;
                        for (int r = 0; r < 400; ++r) {
                            const float py = float(r) + 0.5f; float cA = 0.0f; OsdGraphLineWA(gs, t3, px, py, cA);
                            if (py >= yf + 1.0f && py <= yb + hwS - 0.5f) { ++nIn; bad += cA < 0.999f; }
                            if (py >= yb + hwS + 1.0f) { ++nOut; bad += cA != 0.0f; }
                        }
                    };
                    std::vector<OsdGraphPoint> ps;
                    for (int n = 0; n < 200; ++n) { OsdGraphPoint p; p.t = 0.01 + n * 0.02; p.ms = n == 100 ? 60.0 : 5.0; p.targetMs = 13.9; p.floorMs = 5.0f; p.flags = n == 100 ? kOsdFlRun : 0; ps.push_back(p); }   // one sample per column (two = dense: the riser draws the spike); P901: stamped floors
                    const auto ks = OsdGraphColumns(ps, 4.0, 200);
                    const auto ts = OsdGraphGpuCols(ks, OsdGraphStyles(ks, 240.0));
                    int bad1 = 0, in1 = 0, out1 = 0, nAm = 0;
                    for (int k = 0; k < 200; ++k)
                        if ((unsigned(ts[size_t(k)].c1[3]) & (kOsdGpuAmber | kOsdGpuHeldAmber)) != 0u) { ++nAm; solidCol(ts, k, OsdGraphY(gs, 5.0f), bad1, in1, out1); }
                    std::vector<OsdGraphGpuCol> th(200);
                    for (int k = 0; k < 200; ++k) {
                        const bool am = k >= 10; const float v = am ? 30.0f : 5.0f;
                        th[size_t(k)] = { { k == 10 ? 5.0f : v, v, v, v }, { 0.0f, 13.9f, v, float(kOsdGpuData | kOsdGpuOne | (am ? kOsdGpuAmber | kOsdGpuHeldAmber : 0u)) }, { 5.0f, 0, 0, 0 } };
                    }
                    int bad2 = 0, in2 = 0, out2 = 0, bad3 = 0, in3 = 0, out3 = 0;
                    solidCol(th, 40, OsdGraphY(gs, 5.0f), bad2, in2, out2);
                    solidCol(th, 100, OsdGraphY(gs, 5.0f), bad3, in3, out3);   // P901: the floor is data (c2.x), 90 back included
                    check(bad1 == 0 && bad2 == 0 && bad3 == 0 && nAm >= 1 && in1 > 10 * nAm && out1 > 0 && in2 > 50 && out2 > 0 && in3 > 50 && out3 > 0,
                          L"P898 solid spike fill: an amber column is amber from its line down to the pre-spike line + half the line width (no foot notch, no overshoot), on a line below the target (real column path) and in a long amber run (30 and 90 columns in: P901 floor = the run's start level carried in t3)",
                          std::format(L"real: amber cols {}, solid px {}, below px {}, bad {} | run col 40: {} / {} bad {} | col 100: {} / {} bad {}", nAm, in1, out1, bad1, in2, out2, bad2, in3, out3, bad3));
                }
                {   // P899 live builder OsdGraphBuildA (the filter's call for graph A; osd_picture draws through it), 4K A rect 1432 cols,
                    // QPC 1e13 (11.6 days). A 72 fps ring with frames -2 / -1 missing, so frame 0 (q = 1e13, EXACTLY on absolute column edge
                    // n = 358,000,000) carries a 41.67 ms amber interval. Over 50 nows (1 s after it + odd steps): (a) known answer: that
                    // value is in buffer column n - org (org = ceil(a(now)) - 1432), amber, one sample, and not in the column before;
                    // (b) the builder equals the grid pipeline by hand byte-for-byte; (c) sensitivity: the grid-less pipeline differs in >= 1 now.
                    const double F7 = 1e7; const unsigned NC = 1432; const int64_t qe = 10000000000000LL, nE = 358000000LL;
                    const float rA[4] = { 327, 521, 1759, 711 };
                    std::vector<OsdFrameSample> ring;
                    for (int k = -360; k <= 216; ++k) {
                        if (k == -2 || k == -1) continue;
                        OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 13889; s.kind = kOsdFrReal; ring.push_back(s);
                    }
                    int known = 0, same = 0, differ = 0;
                    for (int st = 0; st < 50; ++st) {
                        const int64_t nq = qe + 10000000 + int64_t(st) * 997;
                        const OsdGraphBuiltA ba = OsdGraphBuildA(ring, nq, F7, 4.0, rA, NC, 2160, 240.0);
                        const int64_t org = int64_t(std::ceil(OsdGraphAbsCol(nq, F7, 4.0, NC))) - int64_t(NC);
                        const int64_t i = nE - org;
                        if (i >= 1 && i < int64_t(ba.t3.size())) {
                            const auto& c = ba.t3[size_t(i)]; const auto& b = ba.t3[size_t(i - 1)]; const unsigned bits = unsigned(c.c1[3]);
                            if ((bits & kOsdGpuOne) && (bits & kOsdGpuAmber) && std::fabs(c.c0[2] - 41.6667f) < 0.01f && b.c0[2] < 20.0f) ++known;
                        }
                        OsdGraphPoint en; const auto pts = OsdGraphPoints(ring, nq, F7, 4.0, OsdGraphTime::Handed, &en);
                        OsdGraphGrid gr; gr.nowQpc = nq; gr.qpcFreq = F7;
                        auto cg = OsdGraphColumns(pts, 4.0, NC, &en, &gr);
                        const OsdGraphScale sg2 = OsdGraphScaleFor(cg, 13.889);
                        const auto tg = OsdGraphGpuCols(cg, OsdGraphStyles(cg, 240.0));
                        const OsdGraphGeom gg = OsdGraphGeomFor(rA, sg2.topMs, sg2.targetMs, unsigned(tg.size()), 2160);
                        if (tg.size() == ba.t3.size() && std::memcmp(tg.data(), ba.t3.data(), tg.size() * sizeof(tg[0])) == 0
                            && std::memcmp(&gg, &ba.geom, sizeof gg) == 0 && ba.points == pts.size()) ++same;
                        auto cn = OsdGraphColumns(pts, 4.0, NC, &en, nullptr);
                        OsdGraphScaleFor(cn, 13.889);
                        const auto tn = OsdGraphGpuCols(cn, OsdGraphStyles(cn, 240.0));
                        if (tn.size() != ba.t3.size() || std::memcmp(tn.data(), ba.t3.data(), tn.size() * sizeof(tn[0])) != 0) ++differ;
                    }
                    check(known == 50 && same == 50 && differ >= 1,
                          L"P899 live builder OsdGraphBuildA: a frame exactly on an absolute column edge at QPC 1e13 lands in the hand-computed grid column (amber, one sample) in all 50 frames; the builder equals the grid pipeline byte-for-byte; the grid-less pipeline gives different columns",
                          std::format(L"known answer {} / 50, equal to the grid pipeline {} / 50, grid-less differs {} / 50", known, same, differ));
                }
                {   // P901 fill floor = the run's START level, carried as data (latched at feed time, t3 c2.x). 72 fps at QPC 1e13, 4K rect
                    // 1432 cols, 240 Hz. Ring A: line 13.9 ms, target 27.778, frames 0..71 keep every third (41.7 ms) = a 1 s run
                    // starting BELOW the target; ring B: target 13.889, odd frames 0..71 missing (27.8 ms) = run from an on-target line.
                    // Expected floor = the pre-run interval (frame 0 - frame -1, as float). Arms: (a) A, now 2 s after the run start; (b) B;
                    // (c) A, now 4.5 s after (start off the left edge, 0.5 s of the run on screen); (c2) A stamped, THEN the samples up to
                    // frame 6 erased (start gone from the snapshot): floor unchanged; (d) A erased first, then stamped (opened mid-run):
                    // floor = the target; (r) A through OsdFrameRing<1024> Push / Snapshot keeps floor + run flag.
                    const double F7 = 1e7; const unsigned NC = 1432; const int64_t qe = 10000000000000LL;
                    const float rA[4] = { 327, 521, 1759, 711 };
                    auto mk = [&](bool b) {
                        std::vector<OsdFrameSample> v;
                        for (int k = -360; k <= 400; ++k) {
                            if (k > 0 && k < 72 && (b ? (k & 1) != 0 : k % 3 != 0)) continue;
                            OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = b ? 13889u : 27778u; s.kind = kOsdFrReal; v.push_back(s);
                        }
                        return v;
                    };
                    const float expF = float(double(std::llround(0 * F7 / 72.0) - std::llround(-1 * F7 / 72.0)) * 1000.0 / F7);
                    // per arm: amber columns, columns whose floor equals `want` within 1e-3 ms
                    auto arm = [&](const std::vector<OsdFrameSample>& v, int64_t nq, float want, int& nAm, int& nOk) {
                        const OsdGraphBuiltA ba = OsdGraphBuildA(v, nq, F7, 4.0, rA, NC, 2160, 240.0);
                        nAm = 0; nOk = 0;
                        for (const auto& c : ba.t3) {
                            const unsigned bits = unsigned(c.c1[3]);
                            if ((bits & kOsdGpuData) == 0u || (bits & (kOsdGpuAmber | kOsdGpuHeldAmber)) == 0u) continue;
                            ++nAm; nOk += std::fabs(c.c2[0] - want) < 1e-3f;
                        }
                    };
                    auto A = mk(false), B = mk(true);
                    OsdGraphStampFloors(A, F7, 240.0); OsdGraphStampFloors(B, F7, 240.0);
                    auto cut = [&](std::vector<OsdFrameSample> v) { const int64_t q6 = qe + std::llround(6 * F7 / 72.0); v.erase(std::remove_if(v.begin(), v.end(), [&](const OsdFrameSample& s) { return s.qpc <= q6; }), v.end()); return v; };
                    auto C2 = cut(A); auto D = cut(mk(false)); OsdGraphStampFloors(D, F7, 240.0);
                    int aA, oA, aB, oB, aC, oC, aC2, oC2, aD, oD;
                    arm(A, qe + 20000000, expF, aA, oA);
                    arm(B, qe + 20000000, expF, aB, oB);
                    arm(A, qe + 45000000, expF, aC, oC);
                    arm(C2, qe + 20000000, expF, aC2, oC2);
                    arm(D, qe + 20000000, 27.778f, aD, oD);
                    auto* rr = new OsdFrameRing<1024>();
                    for (const auto& s : A) rr->Push(s);
                    const auto snap = rr->Snapshot(); delete rr;
                    int rt = 0;
                    for (size_t k = 0; k < snap.size() && k < A.size(); ++k)
                        rt += ((snap[k].flags == A[k].flags) && ((std::isnan(snap[k].floorMs) && std::isnan(A[k].floorMs)) || snap[k].floorMs == A[k].floorMs)) ? 1 : 0;
                    const bool sens = std::fabs(expF - 27.778f) > 10.0f;
                    check(aA >= 30 && oA == aA && aB >= 30 && oB == aB && aC >= 30 && oC == aC && aC2 >= 30 && oC2 == aC2 && aD >= 30 && oD == aD
                          && sens && snap.size() == A.size() && rt == int(A.size()),
                          L"P901 fill floor as data: a run starting below the target, one starting on the target, one whose start scrolled off the left edge and one whose start left the snapshot keep the pre-run line level in every amber column; a graph opened mid-run uses the target; the ring keeps floor + run flag",
                          std::format(L"floor {:.4f}: (a) {}/{} (b) {}/{} (c) off-edge {}/{} (c2) start gone {}/{} (d) mid-run = target {}/{}; ring round trip {}/{}",
                                      expF, oA, aA, oB, aB, oC, aC, oC2, aC2, oD, aD, rt, A.size()));
                }
                {   // P902 (R4b) the filter's live path: OsdGraphLive fed frame by frame (floor latch at Push) + OsdCbFillLive (the filter's
                    // FillOsd body). 72 fps at QPC 1e13, target 27.778, line 13.9 ms, frames 0..71 every third = a 1 s run below the target,
                    // 240 Hz. (a) on, 1080p + 4K: cbuffer + t3 byte-identical to stamp (OsdGraphStampFloors) + OsdGraphBuildA + OsdCbFill
                    // (base 0, fewer than N - 1 samples: the re-stamped snapshot is an independent reference); (b) off: false, sentinel t3
                    // untouched, cbuffer == the no-graph OsdCbFill, graph on = 0; on with live = nullptr: false too; (c) Reset mid-run: the
                    // run's floor = its target, the snapshot holds only post-reset samples; (d) want = false: ring count unchanged, the
                    // off -> on edge restarts the latch (floor = target).
                    const double F7 = 1e7; const int64_t qe = 10000000000000LL;
                    std::vector<OsdFrameSample> A;
                    for (int k = -360; k <= 400; ++k) {
                        if (k > 0 && k < 72 && k % 3 != 0) continue;
                        OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 27778u; s.kind = kOsdFrReal; A.push_back(s);
                    }
                    float gl[kOsdAtlasGlyphs][2] = {};
                    for (int i = 0; i < kOsdAtlasGlyphs; ++i) { gl[i][0] = float(i * 30); gl[i][1] = 24.0f; }
                    const std::vector<std::wstring> ln = { L"PushMPC  graph test", L"Output\t72.000 fps", L"Frames\t13.9 ms" };
                    auto live = std::make_unique<OsdGraphLive<>>();
                    for (const auto& s : A) live->Feed(s, F7, 240.0, true);
                    std::vector<OsdFrameSample> St = A; OsdGraphStampFloors(St, F7, 240.0);
                    const int64_t nowQ = qe + std::llround(2.0 * F7);
                    int eqOn = 0, upOn = 0; size_t colsOn = 0;
                    for (unsigned oh : { 1080u, 2160u }) {
                        const unsigned ow = oh * 16 / 9;
                        auto cL = std::make_unique<OsdCb>(); auto cR = std::make_unique<OsdCb>();
                        std::vector<OsdGraphGpuCol> tL;
                        upOn += OsdCbFillLive(*cL, ln, gl, 4000.0f, 48.0f, ow, oh, false, true, live.get(), nowQ, F7, tL) ? 1 : 0;
                        const OsdLayout lo = OsdLayoutFor(ln, gl, 48.0f, ow, oh, false, OsdGraphBlockH(oh));
                        const OsdGraphBuiltA ba = OsdGraphBuildA(St, nowQ, F7, 4.0, lo.graphA, unsigned(lo.graphCols), oh, 240.0);
                        OsdCbFill(*cR, lo, gl, 4000.0f, 48.0f, &ba.geom);
                        colsOn += tL.size();
                        eqOn += (std::memcmp(cL.get(), cR.get(), sizeof(OsdCb)) == 0 && tL.size() == ba.t3.size() && !tL.empty()
                                 && std::memcmp(tL.data(), ba.t3.data(), tL.size() * sizeof(OsdGraphGpuCol)) == 0 && ba.amber >= 30 && cL->graphScale[3] > 0.5f) ? 1 : 0;
                    }
                    // (b) off path
                    std::vector<OsdGraphGpuCol> sent(3); for (auto& g : sent) { g.c0[0] = 123.0f; g.c2[3] = -7.0f; }
                    const std::vector<OsdGraphGpuCol> sent0 = sent;
                    auto cO = std::make_unique<OsdCb>(); auto cP = std::make_unique<OsdCb>(); auto cN = std::make_unique<OsdCb>();
                    const bool upOff = OsdCbFillLive(*cO, ln, gl, 4000.0f, 48.0f, 1920u, 1080u, false, false, live.get(), nowQ, F7, sent);
                    const bool upNull = OsdCbFillLive<8192>(*cN, ln, gl, 4000.0f, 48.0f, 1920u, 1080u, false, true, nullptr, nowQ, F7, sent);
                    OsdCbFill(*cP, OsdLayoutFor(ln, gl, 48.0f, 1920u, 1080u, false), gl, 4000.0f, 48.0f);
                    const bool offOk = !upOff && !upNull && std::memcmp(sent.data(), sent0.data(), sent.size() * sizeof(OsdGraphGpuCol)) == 0
                                       && std::memcmp(cO.get(), cP.get(), sizeof(OsdCb)) == 0 && std::memcmp(cN.get(), cP.get(), sizeof(OsdCb)) == 0 && cO->graphScale[3] == 0.0f;
                    // (c) Reset mid-run (after frame 9 = inside the run): post-reset run samples floor = target 27.778
                    auto lr = std::make_unique<OsdGraphLive<>>(); size_t baseIdx = 0; int runTgt = 0, runN = 0;
                    for (const auto& s : A) { lr->Feed(s, F7, 240.0, true); if (s.qpc == qe + std::llround(9 * F7 / 72.0)) { lr->Reset(); baseIdx = size_t(lr->ring.count.load()); } }
                    const auto sr = lr->ring.Snapshot(lr->base.load());
                    for (const auto& s : sr) if (s.flags & kOsdFlRun) { ++runN; runTgt += s.floorMs == 27.778f ? 1 : 0; }
                    const bool resetOk = runN >= 15 && runTgt == runN && sr.size() == A.size() - baseIdx;
                    // (d) gate: want = false leaves the ring alone; off -> on inside the run restarts the latch
                    auto lg = std::make_unique<OsdGraphLive<>>(); uint64_t cntOff = 0; int gRun = 0, gTgt = 0;
                    for (const auto& s : A) {
                        const bool want = s.qpc >= qe + std::llround(9 * F7 / 72.0);
                        lg->Feed(s, F7, 240.0, want);
                        if (!want) cntOff = lg->ring.count.load();
                    }
                    for (const auto& s : lg->ring.Snapshot(lg->base.load())) if (s.flags & kOsdFlRun) { ++gRun; gTgt += s.floorMs == 27.778f ? 1 : 0; }
                    const bool gateOk = cntOff == 0 && gRun >= 15 && gTgt == gRun;
                    // sensitivity: the un-reset live ring's run floor is the pre-run line (13.9), not the target
                    int sensN = 0; for (const auto& s : live->ring.Snapshot()) if ((s.flags & kOsdFlRun) && std::fabs(s.floorMs - 13.889f) < 0.5f) ++sensN;
                    check(eqOn == 2 && upOn == 2 && offOk && resetOk && gateOk && sensN >= 15,
                          L"P902 live graph path: the ring fed frame by frame with the floor latch at Push + OsdCbFillLive (the filter's FillOsd body) give the same cbuffer and t3 bytes as stamping + OsdGraphBuildA + OsdCbFill at 1080p and 4K; the off path uploads nothing and keeps the old box; a reset or an off -> on edge mid-run fills down to the target",
                          std::format(L"on: identical {}/2, upload {}/2, {} cols; off ok {}; reset run floors = target {}/{}; gate: count while off {}, run floors = target {}/{}; un-reset run floor = pre-run line {}",
                                      eqOn, upOn, colsOn, offOk ? 1 : 0, runTgt, runN, cntOff, gTgt, gRun, sensN));
                    {   // P908: the box width latch through the shared fill (OsdCbFillLive + a REAL OsdGraphLive, as FillOsd runs it).
                        // Reset() (the filter calls it on a new file, a seek and a resume: code reading) and the Feed want off -> on edge
                        // (Basic -> Stats / OSD on) bump resets and clear the latch; an output size change clears it; a shorter text never
                        // narrows the box. Each fill after a reset feeds a few samples first, so t3 is never built from an empty snapshot.
                        auto lw = std::make_unique<OsdGraphLive<>>(); OsdWidthLatch wl8; size_t fi = 0;
                        auto feed = [&](int n, bool want) { for (int k = 0; k < n && fi < A.size(); ++k, ++fi) lw->Feed(A[fi], F7, 240.0, want); };
                        const std::wstring aS = L"Auto now\tsteady", aL = L"Auto now\t" + std::wstring(150, L'a');
                        int t3n = 0, fills = 0;
                        auto fill = [&](const std::wstring& an, unsigned oh) {
                            auto c = std::make_unique<OsdCb>(); std::vector<OsdGraphGpuCol> t;
                            const std::vector<std::wstring> l8 = { L"PushMPC  graph test", an, L"Frames\t13.9 ms" };
                            const int64_t nq = fi ? A[fi - 1].qpc : qe;
                            const bool up = OsdCbFillLive(*c, l8, gl, 4000.0f, 48.0f, oh * 16 / 9, oh, false, true, lw.get(), nq, F7, t, &wl8);
                            ++fills; t3n += (up && !t.empty()) ? 1 : 0;
                            return c->box[2] - c->box[0]; };
                        feed(400, true);
                        const float s1 = fill(aS, 1080), l1 = fill(aL, 1080), s2 = fill(aS, 1080);            // grow, then a shorter text keeps it
                        const uint32_t r0 = lw->resets.load();
                        lw->Reset(); feed(20, true); const float s3 = fill(aS, 1080);                          // Reset: cleared
                        const uint32_t r1 = lw->resets.load();
                        const float l2 = fill(aL, 1080), s4 = fill(aS, 1080);                                  // grows again, kept
                        feed(5, false); feed(20, true); const float s5 = fill(aS, 1080);                       // off -> on edge: cleared
                        const uint32_t r2 = lw->resets.load();
                        const float l3 = fill(aL, 1080), k4 = fill(aS, 2160);                                  // size change: cleared at 4K
                        const float n4 = OsdLayoutFor({ L"PushMPC  graph test", aS, L"Frames\t13.9 ms" }, gl, 48.0f, 3840, 2160, false, OsdGraphBlockH(2160)).box[2]
                                       - OsdLayoutFor({ L"PushMPC  graph test", aS, L"Frames\t13.9 ms" }, gl, 48.0f, 3840, 2160, false, OsdGraphBlockH(2160)).box[0];
                        const float s6 = fill(aS, 1080);                                                       // back to 1080: cleared again
                        const bool ok8 = l1 > s1 && s2 == l1 && s3 == s1 && r1 == r0 + 1 && l2 == l1 && s4 == l1 && s5 == s1 && r2 == r1 + 1
                                         && l3 == l1 && k4 == n4 && s6 == s1 && t3n == fills;
                        check(ok8, L"P908 box width latch through OsdCbFillLive + a real OsdGraphLive: a shorter Auto now text never narrows the box; Reset() (new file / seek / resume) and the want off -> on edge (Basic -> Stats) bump resets and clear it; an output size change clears it; t3 built at every fill",
                              std::format(L"short {:.2f} long {:.2f} short {:.2f}; Reset {:.2f} (resets {} -> {}); long {:.2f} short {:.2f}; off->on {:.2f} (resets -> {}); long {:.2f} 4K {:.2f} vs natural {:.2f}; 1080 again {:.2f}; t3 {}/{}",
                                          s1, l1, s2, s3, r0, r1, l2, s4, s5, r2, l3, k4, n4, s6, t3n, fills));
                    }
                }
                {   // G1 (graph redesign data model): per-second buckets for the 90 s line + per-frame pacing stats (5 s), known answers.
                    const double F7 = 1e7; const int64_t qe = 10000000000000LL;
                    const double T = 1001.0 / 24000.0;   // 23.976 source frame, s
                    wchar_t gb[512];
                    auto feedAll = [&](OsdGraphLive<>& L, const std::vector<OsdFrameSample>& v) { for (const auto& s : v) L.Feed(s, F7, 240.0, true); };
                    // 23.976 x3 FG for `secs` s; source frames in `miss` are not delivered (the first one fed once as a drop marker)
                    auto fg3 = [&](double secs, std::vector<int> miss) { std::vector<OsdFrameSample> v; bool dropFed = false;
                        for (int j = 0; j * T / 3.0 <= secs; ++j) {
                            const int r = j / 3; OsdFrameSample s; s.qpc = qe + std::llround(j * T / 3.0 * F7); s.targetUs = 13903u;
                            s.kind = j % 3 == 0 ? kOsdFrReal : kOsdFrGen; s.fgLevel = 3;
                            if (std::find(miss.begin(), miss.end(), r) != miss.end()) {
                                if (!dropFed) { s.flags = kOsdFlDropped; v.push_back(s); dropFed = true; }
                                continue;
                            }
                            v.push_back(s);
                        }
                        return v; };
                    // exact-tick sequence from (count, interval ticks) runs, all real frames
                    auto runs = [&](std::vector<std::pair<int, int64_t>> rs) { std::vector<OsdFrameSample> v; int64_t t = qe;
                        OsdFrameSample s0; s0.qpc = t; s0.targetUs = 14000u; v.push_back(s0);
                        for (auto [n, d] : rs) for (int k = 0; k < n; ++k) { t += d; OsdFrameSample s; s.qpc = t; s.targetUs = 14000u; v.push_back(s); }
                        return v; };
                    // (a) steady 23.976 x3, 10 s
                    auto la = std::make_unique<OsdGraphLive<>>(); const auto va = fg3(10.1, {}); feedAll(*la, va);
                    const auto ba = la->Seconds(); bool okA = ba.size() == 10; int redA = 0;
                    for (const auto& k : ba) { okA = okA && std::fabs(k.outFps - 71.928) < 0.01 && std::fabs(k.realFps - 23.976) < 0.01; redA += k.red; }
                    const OsdPaceStats pa = la->Pace(va.back().qpc, F7);
                    okA = okA && redA == 0 && OsdSecRangeTop(ba) == 72.0 && std::fabs(pa.fps - 71.928) < 0.05 && pa.jitter < 0.001 && pa.jitterLevel == 0
                          && pa.hitches == 0 && std::fabs(pa.low1Fps - 71.928) < 0.05 && std::fabs(pa.low01Fps - 71.928) < 0.05;
                    swprintf(gb, 512, L"buckets %zu red %d out0 %.3f real0 %.3f top %.0f fps %.3f jit %.5f hitch %u low1 %.3f low01 %.3f",
                             ba.size(), redA, ba.empty() ? 0.0 : ba[0].outFps, ba.empty() ? 0.0 : ba[0].realFps, OsdSecRangeTop(ba), pa.fps, pa.jitter, pa.hitches, pa.low1Fps, pa.low01Fps);
                    check(okA, L"G1 (a) steady 23.976 x3 10 s: 10 buckets at 71.928 / real 23.976, none red, top 72 (not 73), FPS 71.93, jitter green, 0 hitches", gb);
                    // (b) one missed source frame (fed once as a drop marker): realMin 11.988, not red, 1 hitch
                    auto lb = std::make_unique<OsdGraphLive<>>(); const auto vb = fg3(10.1, { 125 }); feedAll(*lb, vb);
                    const auto bb = lb->Seconds(); int redB = 0; double minB = 1e9; size_t atB = 0;
                    for (size_t i = 0; i < bb.size(); ++i) { redB += bb[i].red; if (bb[i].realMinFps < minB) { minB = bb[i].realMinFps; atB = i; } }
                    const OsdPaceStats pb = lb->Pace(vb.back().qpc, F7);
                    swprintf(gb, 512, L"red %d realMin %.3f at s%zu (real avg %.3f) hitches %u pending %u", redB, minB, atB, bb.empty() ? 0.0 : bb[atB].realFps, pb.hitches, pb.pending);
                    check(redB == 0 && std::fabs(minB - 11.988) < 0.01 && atB == 5 && pb.hitches == 1, L"G1 (b) one missed source frame (+ its drop marker): real min 11.99 in second 5, not red, 1 hitch", gb);
                    // (c) two in a row: red (min 7.99 < avg / 2), exactly one red second, 1 hitch
                    auto lc = std::make_unique<OsdGraphLive<>>(); const auto vc = fg3(10.1, { 125, 126 }); feedAll(*lc, vc);
                    const auto bc = lc->Seconds(); int redC = 0; double minC = 1e9; size_t atC = 0;
                    for (size_t i = 0; i < bc.size(); ++i) { redC += bc[i].red; if (bc[i].realMinFps < minC) { minC = bc[i].realMinFps; atC = i; } }
                    const OsdPaceStats pc = lc->Pace(vc.back().qpc, F7);
                    swprintf(gb, 512, L"red %d realMin %.3f at s%zu red there %d hitches %u", redC, minC, atC, bc.empty() ? 0 : int(bc[atC].red), pc.hitches);
                    check(redC == 1 && std::fabs(minC - 7.992) < 0.01 && atC == 5 && bc[atC].red && pc.hitches == 1, L"G1 (c) two missed source frames in a row: real min 7.99, that second red (only it), 1 hitch", gb);
                    // (d) exact ticks: 100 x 14 ms prelude, 50 x 14, one 56, 50 x 14, a 2 s FG drop (48 x 42 ms), 109 x 14
                    auto ld = std::make_unique<OsdGraphLive<>>(); const auto vd = runs({ { 100, 140000 }, { 50, 140000 }, { 1, 560000 }, { 50, 140000 }, { 48, 420000 }, { 109, 140000 } });
                    feedAll(*ld, vd); const OsdPaceStats pd = ld->Pace(vd.back().qpc, F7);
                    swprintf(gb, 512, L"n %u n1s %u fps %.4f ft %.4f jit %.6f (%d) low1 %.4f low01 %.4f hitches %u pending %u",
                             pd.n, pd.n1s, pd.fps, pd.frameMs, pd.jitter, pd.jitterLevel, pd.low1Fps, pd.low01Fps, pd.hitches, pd.pending);
                    check(pd.n == 259 && pd.n1s == 72 && std::fabs(pd.fps - 71.4286) < 0.001 && std::fabs(pd.frameMs - 19.35135) < 0.0001
                          && std::fabs(pd.jitter - 0.0280413) < 0.00001 && pd.jitterLevel == 0 && std::fabs(pd.low1Fps - 23.8095) < 0.001
                          && std::fabs(pd.low01Fps - 17.8571) < 0.001 && pd.hitches == 1 && pd.pending == 0,
                          L"G1 (d) 1 real hitch + a 2 s FG drop in 5 s: 1 hitch; n 259, FPS 71.43, 19.35 ms, jitter 2.80 %, 1 % low 23.81, 0.1 % 17.86", gb);
                    // (h) 3x -> 2x for 2 s with +-0.3 ms jitter: 0 hitches; (i) a 126 ms hitch inside a 1x run: 1 hitch
                    std::vector<std::pair<int, int64_t>> rh = { { 215, 140000 } };
                    for (int k = 0; k < 95; ++k) rh.push_back({ 1, 210000 + ((k * 7 + 3) % 5 < 2 ? 3000 : -3000) });
                    rh.push_back({ 110, 140000 });
                    auto lh = std::make_unique<OsdGraphLive<>>(); const auto vh = runs(rh); feedAll(*lh, vh); const OsdPaceStats ph = lh->Pace(vh.back().qpc, F7);
                    auto li = std::make_unique<OsdGraphLive<>>(); const auto vi = runs({ { 100, 140000 }, { 36, 420000 }, { 1, 1260000 }, { 36, 420000 }, { 20, 140000 } });
                    feedAll(*li, vi); const OsdPaceStats pi = li->Pace(vi.back().qpc, F7);
                    swprintf(gb, 512, L"3x->2x jittered: hitches %u pending %u; hitch in 1x run: hitches %u", ph.hitches, ph.pending, pi.hitches);
                    check(ph.hitches == 0 && ph.pending == 0 && pi.hitches == 1, L"G1 (h/i) 3x -> 2x with +-0.3 ms jitter for 2 s: 0 hitches; a 126 ms stall inside a 1x run: 1 hitch", gb);
                    // (j) a 1.2 s freeze (longer than the 1 s lookback): 1 hitch (the lookback starts at the interval's start)
                    auto lj = std::make_unique<OsdGraphLive<>>(); const auto vj = runs({ { 150, 140000 }, { 1, 12000000 }, { 150, 140000 } });
                    feedAll(*lj, vj); const OsdPaceStats pj = lj->Pace(vj.back().qpc, F7);
                    swprintf(gb, 512, L"hitches %u pending %u n %u", pj.hitches, pj.pending, pj.n);
                    check(pj.hitches == 1 && pj.pending == 0, L"G1 (j) a 1.2 s freeze between 14 ms runs: 1 hitch (not eaten by its own 1 s lookback)", gb);
                    // (e) a frame exactly on a second boundary goes to the later second (4 fps exact: frame 4 at 1.000 s)
                    auto le = std::make_unique<OsdGraphLive<>>(); std::vector<OsdFrameSample> ve;
                    for (int k = 0; k <= 8; ++k) { OsdFrameSample s; s.qpc = qe + k * 2500000LL; s.targetUs = 250000u; ve.push_back(s); }
                    feedAll(*le, ve); const auto be = le->Seconds();
                    swprintf(gb, 512, L"buckets %zu outN %u / %u fps %.3f / %.3f red %d / %d", be.size(), be.size() > 0 ? be[0].outN : 0u, be.size() > 1 ? be[1].outN : 0u,
                             be.size() > 0 ? be[0].outFps : 0.0, be.size() > 1 ? be[1].outFps : 0.0, be.size() > 0 ? int(be[0].red) : -1, be.size() > 1 ? int(be[1].red) : -1);
                    check(be.size() == 2 && be[0].outN == 3 && be[1].outN == 4 && be[0].outFps == 4.0f && be[1].outFps == 4.0f && !be[0].red && !be[1].red,
                          L"G1 (e) frame exactly on the 1 s boundary counts in the later second (3 then 4 intervals, 4.000 fps both)", gb);
                    // (f) Reset (new file / seek / resume) and the want off -> on edge (Basic -> Stats) clear buckets and stats
                    la->Reset(); const size_t afterReset = la->Seconds().size();
                    for (int k = 0; k < 10; ++k) { OsdFrameSample s; s.qpc = va.back().qpc + (k + 1) * 139028LL; s.targetUs = 13903u; la->Feed(s, F7, 240.0, true); }
                    const OsdPaceStats pf = la->Pace(va.back().qpc + 10 * 139028LL, F7);
                    OsdFrameSample off; off.qpc = va.back().qpc + 11 * 139028LL; lb->Feed(off, F7, 240.0, false);
                    off.qpc += 139028LL; lb->Feed(off, F7, 240.0, true); const size_t afterEdge = lb->Seconds().size();
                    swprintf(gb, 512, L"after Reset %zu, stats n %u; after off -> on %zu (before %zu)", afterReset, pf.n, afterEdge, bb.size());
                    check(afterReset == 0 && pf.n == 9 && afterEdge == 0 && bb.size() == 10, L"G1 (f) Reset and the want off -> on edge clear the 90 s buckets; stats see only post-reset frames", gb);
                    // (g) range top: own nominal per bucket
                    auto bk = [](float o, float n) { OsdSecBucket k; k.outFps = o; k.nominalFps = n; return k; };
                    const double g1 = OsdSecRangeTop({ bk(66.0f, 72.0f) }), g2 = OsdSecRangeTop({ bk(71.0f, 71.928f) }),
                                 g3 = OsdSecRangeTop({ bk(72.3f, 71.928f), bk(24.0f, 23.976f) }), g4 = OsdSecRangeTop({});
                    swprintf(gb, 512, L"%.0f %.0f %.0f %.0f", g1, g2, g3, g4);
                    check(g1 == 66 && g2 == 72 && g3 == 72 && g4 == 0, L"G1 (g) range top: 66 at nominal 72 -> 66; 71.0 / 71.928 -> 72; a 3x 72.3 second while FG is now 1x -> 72; empty 0", gb);
                    // G2 (k / k2): a slow source at 3x (every 3rd frame real, targetUs = the OUTPUT interval): 0.5 fps and 1 fps sources
                    // (output nominal 1.5 / 3) for 12 s: no red second (source nominal < 1.5)
                    auto slow = [&](double srcFps, int& redN, size_t& n) {
                        auto L = std::make_unique<OsdGraphLive<>>(); std::vector<OsdFrameSample> v;
                        const double oi = 1.0 / (3.0 * srcFps);
                        for (int k = 0; k * oi <= 12.0; ++k) { OsdFrameSample s; s.qpc = qe + std::llround(k * oi * F7); s.targetUs = uint32_t(std::llround(oi * 1e6)); s.kind = (k % 3 == 0) ? kOsdFrReal : kOsdFrGen; v.push_back(s); }
                        feedAll(*L, v); const auto b = L->Seconds(); n = b.size(); redN = 0; for (const auto& x : b) redN += x.red ? 1 : 0;
                    };
                    int rk = -1, rk2 = -1; size_t nk = 0, nk2 = 0; slow(0.5, rk, nk); slow(1.0, rk2, nk2);
                    swprintf(gb, 512, L"0.5 fps src: %zu buckets, %d red; 1 fps src: %zu buckets, %d red", nk, rk, nk2, rk2);
                    check(nk >= 10 && rk == 0 && nk2 >= 10 && rk2 == 0, L"G2 (k / k2) a 0.5 fps or 1 fps source at 3x: no red second (still / slow source stays green)", gb);
                    // G2 (l): 24 fps 1x, frames k = 0..71, then a stall to 4.5 s, 24 fps for 3.5 s: red exactly at seconds 3 (empty) and 4 (the stall's end)
                    auto ll = std::make_unique<OsdGraphLive<>>(); std::vector<OsdFrameSample> vl;
                    for (int k = 0; k < 72; ++k) { OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 24.0); s.targetUs = 41667u; vl.push_back(s); }
                    for (int k = 0; k < 84; ++k) { OsdFrameSample s; s.qpc = qe + std::llround((4.5 + k / 24.0) * F7); s.targetUs = 41667u; vl.push_back(s); }
                    feedAll(*ll, vl); const auto bl = ll->Seconds();
                    std::wstring redIdx; for (size_t i = 0; i < bl.size(); ++i) if (bl[i].red) redIdx += std::to_wstring(i) + L" ";
                    swprintf(gb, 512, L"%zu buckets, red at: %ls", bl.size(), redIdx.c_str());
                    check(bl.size() == 7 && redIdx == L"3 4 ", L"G2 (l) 24 fps with a 1.5 s stall: red exactly at the empty second 3 and the stall's end second 4", gb);
                    // G3 (p): a 0.5 fps source at 4x (targetUs 500000 = output nominal 2 >= 1.5, every 4th frame real) for 12 s: 0 red, and
                    // seconds with no real interval exist (so the real / out ratio, not the output nominal, kept them green)
                    {
                        auto L = std::make_unique<OsdGraphLive<>>(); std::vector<OsdFrameSample> v;
                        for (int k = 0; k * 0.5 <= 12.0; ++k) { OsdFrameSample s; s.qpc = qe + std::llround(k * 0.5 * F7); s.targetUs = 500000u; s.kind = (k % 4 == 0) ? kOsdFrReal : kOsdFrGen; v.push_back(s); }
                        feedAll(*L, v); const auto b = L->Seconds(); int redN = 0, noReal = 0;
                        for (const auto& x : b) { redN += x.red ? 1 : 0; noReal += x.realN == 0 ? 1 : 0; }
                        swprintf(gb, 512, L"%zu buckets, %d red, %d without a real interval", b.size(), redN, noReal);
                        check(b.size() >= 10 && redN == 0 && noReal > 0, L"G3 (p) a 0.5 fps source at 4x (output nominal 2): no red second; the real / out ratio decides", gb);
                    }
                    // G3 (n): OsdGraphBuildSec: a 3x 72.3 second (nominal 71.928) clamps to the top 72; a red 24 second; scale { 72, 0, 2, on },
                    // mode style.w 1; only stall seconds (top 0) -> top 1, still on
                    {
                        auto sk = [](float o, float n, bool red) { OsdSecBucket k; k.outFps = o; k.nominalFps = n; k.red = red; return k; };
                        const float ra[4] = { 0.0f, 0.0f, 900.0f, 102.5f };
                        const OsdGraphBuiltSec s1 = OsdGraphBuildSec({ sk(72.3f, 71.928f, false), sk(24.0f, 23.976f, true) }, ra, 1080);
                        const OsdGraphBuiltSec s0 = OsdGraphBuildSec({ sk(0.0f, 0.0f, true) }, ra, 1080);
                        const bool ok = s1.topFps == 72.0 && s1.t3.size() == 2 && s1.t3[0].c0[0] == 72.0f && s1.t3[0].c0[1] == 0.0f && s1.t3[1].c0[0] == 24.0f
                                        && s1.t3[1].c0[1] == 1.0f && s1.red == 1 && s1.geom.scale[0] == 72.0f && s1.geom.scale[1] == 0.0f && s1.geom.scale[2] == 2.0f
                                        && s1.geom.scale[3] == 1.0f && s1.geom.style[3] == 1.0f && s1.t3[0].c1[3] == 0.0f && s1.t3[1].c2[0] == 0.0f
                                        && s0.geom.scale[0] == 1.0f && s0.geom.scale[3] == 1.0f && s0.red == 1;
                        swprintf(gb, 512, L"top %.0f, c0 %.3f / %.3f, red %u, scale %.0f %.0f %.0f %.0f, style.w %.0f; stall-only top %.0f", s1.topFps, s1.t3[0].c0[0], s1.t3[1].c0[0],
                                 s1.red, s1.geom.scale[0], s1.geom.scale[1], s1.geom.scale[2], s1.geom.scale[3], s1.geom.style[3], s0.geom.scale[0]);
                        check(ok, L"G3 (n) OsdGraphBuildSec: 72.3 clamps to the top 72, red flag per second, scale { top, 0, n, on }, mode 1", gb);
                        // G3 (o): the mirror (kHlsl OsdGraphDrawSec): 90 seconds at 36 of top 72, red at second 45; A 900 x 102.5 -> 10 px per
                        // second, y(36) = 51.25 (1080: line 1.5 px). Green between seconds 10 / 11 (x 110) = Line ink; red tick at x 455 (y 20) =
                        // Mark ink; a far pixel unchanged; 3 seconds -> the newest at x 895 (fills from the right); mode 0 on the same t3 draws nothing
                        std::vector<OsdGraphGpuCol> tq(90, OsdGraphGpuCol{}); for (auto& e : tq) e.c0[0] = 36.0f; tq[45].c0[1] = 1.0f;
                        OsdGraphGeom gq = OsdGraphGeomFor(ra, 72.0f, 0.0f, 90, 1080); gq.style[3] = 1.0f;
                        auto px = [&](const OsdGraphGeom& g, const std::vector<OsdGraphGpuCol>& t, float x, float y, int ch) { float c[3] = { 0.2f, 0.2f, 0.2f }; OsdGraphDraw(g, t, kOsdPalette, x, y, c); return c[ch]; };
                        const float gG = px(gq, tq, 110.0f, 51.25f, 1), gR = px(gq, tq, 455.0f, 20.0f, 0), gF = px(gq, tq, 300.0f, 20.0f, 0);
                        OsdGraphGeom g3s = gq; g3s.scale[2] = 3.0f; OsdGraphGeom g0 = gq; g0.style[3] = 0.0f;
                        const float x3 = OsdGraphSecX(g3s, 2), m0 = px(g0, tq, 110.0f, 51.25f, 1);
                        const bool okM = std::fabs(gG - kOsdPalette[int(OsdCol::Line)][1]) < 1e-6f && std::fabs(gR - kOsdPalette[int(OsdCol::Mark)][0]) < 1e-6f
                                         && gF == 0.2f && x3 == 895.0f && m0 == 0.2f;
                        swprintf(gb, 512, L"green G %.4f (ink %.4f), red R %.4f (ink %.4f), far %.4f, newest of 3 at x %.2f, mode 0 %.4f", gG, kOsdPalette[int(OsdCol::Line)][1],
                                 gR, kOsdPalette[int(OsdCol::Mark)][0], gF, x3, m0);
                        check(okM, L"G3 (o) 90 s line mirror: green between seconds, red full-height tick, far pixel unchanged, fills from the right, mode 0 untouched", gb);
                        // G10 (a): the 0 baseline (scale[1] = 1, OsdGraphBuildSec baseline = true): BuildSec sets only scale[1] (t3 + every other geom
                        // field equal); mirror on gq: the baseline row yb = floor(y(0)) + 0.5 at x 300 (no line, no tick) = 85 % Dim when on, 0.2 when
                        // off; rows yb -/+ tw untouched either way; the green line pixel (110, 51.25) and the red tick on the baseline row (455, yb)
                        // equal with the flag on and off (masked by the line / tick, drawn under them)
                        {
                            const OsdGraphBuiltSec sB = OsdGraphBuildSec({ sk(72.3f, 71.928f, false), sk(24.0f, 23.976f, true) }, ra, 1080, true);
                            OsdGraphGeom sBg = sB.geom; sBg.scale[1] = 0.0f;
                            const bool okB = sB.geom.scale[1] == 1.0f && std::memcmp(&sBg, &s1.geom, sizeof(sBg)) == 0 && sB.t3.size() == s1.t3.size()
                                             && std::memcmp(sB.t3.data(), s1.t3.data(), sB.t3.size() * sizeof(OsdGraphGpuCol)) == 0;
                            OsdGraphGeom gb1 = gq; gb1.scale[1] = 1.0f;
                            const float tw = std::max(1.0f, std::round(gq.style[2])), yb = std::floor(OsdGraphY(gq, 0.0f)) + 0.5f;
                            const float wantB = 0.2f + (kOsdPalette[int(OsdCol::Dim)][0] - 0.2f) * 0.85f;
                            const float bOn = px(gb1, tq, 300.0f, yb, 0), bOff = px(gq, tq, 300.0f, yb, 0), uOn = px(gb1, tq, 300.0f, yb - tw, 0), dOn = px(gb1, tq, 300.0f, yb + tw, 0);
                            const float lOn = px(gb1, tq, 110.0f, 51.25f, 1), lOff = px(gq, tq, 110.0f, 51.25f, 1), rOn = px(gb1, tq, 455.0f, yb, 0), rOff = px(gq, tq, 455.0f, yb, 0);
                            const bool okP = std::fabs(bOn - wantB) < 1e-6f && bOff == 0.2f && uOn == 0.2f && dOn == 0.2f && lOn == lOff && rOn == rOff
                                             && std::fabs(rOn - kOsdPalette[int(OsdCol::Mark)][0]) < 1e-6f && wantB != 0.2f;
                            swprintf(gb, 512, L"build scale[1] %.0f, rest equal %d; tw %.0f, yb %.2f: on %.4f (want %.4f), off %.4f, above %.4f, below %.4f, line %.4f / %.4f, tick %.4f / %.4f",
                                     sB.geom.scale[1], int(okB), tw, yb, bOn, wantB, bOff, uOn, dOn, lOn, lOff, rOn, rOff);
                            check(okB && okP, L"G10 (a) 0 baseline: BuildSec flag sets only scale[1]; mirror draws Dim 85 % on the y(0) row under the line / tick, nothing when off", gb);
                        }
                        // G4 (q): OsdGraphBuildFrm: frames every 138890 ticks (F 1e7, 13.889 ms, target 13889 us) k = 0 .. 330, k 200 / 201 missing
                        // (one 41.667 ms interval); now = frame 330: 286 intervals end in the 4 s window + the entering one at x = A.l -> n 287,
                        // amber 1, max 41.667, top 5 x 13.889, mode 2, newest x = A.r, inset = 0.75 + 0.5 + 5 % of A's height (5.125)
                        {
                            std::vector<OsdFrameSample> v; const int64_t q0 = 1000000000;
                            for (int k = 0; k <= 330; ++k) { if (k == 200 || k == 201) continue; OsdFrameSample s; s.qpc = q0 + int64_t(k) * 138890; s.targetUs = 13889u; s.kind = kOsdFrReal; v.push_back(s); }
                            const OsdGraphBuiltFrm bf = OsdGraphBuildFrm(v, q0 + 330LL * 138890, 1e7, ra, 1080);
                            const bool okF = bf.t3.size() == 287 && bf.amber == 1 && std::fabs(bf.maxMs - 41.667) < 1e-6 && std::fabs(bf.topMs - 69.445) < 1e-6
                                             && bf.clamped == 0 && bf.cut == 0 && bf.geom.style[3] == 2.0f && bf.geom.scale[2] == 287.0f && bf.geom.scale[3] == 1.0f
                                             && bf.t3.front().c0[1] == 0.0f && bf.t3.back().c0[1] == 900.0f && std::fabs(bf.geom.style[1] - 6.375f) < 1e-5f;
                            swprintf(gb, 512, L"n %zu, amber %u, max %.4f ms, top %.4f ms, clamped %u, cut %u, mode %.0f, first x %.3f, last x %.3f, inset %.4f", bf.t3.size(), bf.amber,
                                     bf.maxMs, bf.topMs, bf.clamped, bf.cut, bf.geom.style[3], bf.t3.empty() ? -1.0f : bf.t3.front().c0[1], bf.t3.empty() ? -1.0f : bf.t3.back().c0[1], bf.geom.style[1]);
                            check(okF, L"G4 (q) OsdGraphBuildFrm: one point per interval in 4 s + the entering one, amber spike, top 5x target, mode 2, headroom inset", gb);
                        }
                        // G4 (r): the mirror (kHlsl OsdGraphDrawFrm): 91 points x 0, 10 .. 900 at 10 ms (target 10, top 50), point 45 at 40 ms; A 900 x
                        // 102.5, inset 1.25 -> y(10) 81.25, y(40) 21.25, 2x guide y 61.5. Steady line pixel = Line ink, apex (450, 21.25) = Warn ink, far
                        // (300, 50) unchanged, 2x guide dash on (x 2) = 85 % Dim, dash off (x 6) unchanged
                        {
                            std::vector<OsdGraphGpuCol> tf(91, OsdGraphGpuCol{}); for (int k = 0; k < 91; ++k) { tf[size_t(k)].c0[0] = 10.0f; tf[size_t(k)].c0[1] = 10.0f * float(k); } tf[45].c0[0] = 40.0f;
                            OsdGraphGeom gf = OsdGraphGeomFor(ra, 50.0f, 10.0f, 91, 1080); gf.style[3] = 2.0f;
                            auto pf = [&](float x, float y, int ch) { float c[3] = { 0.2f, 0.2f, 0.2f }; OsdGraphDraw(gf, tf, kOsdPalette, x, y, c); return c[ch]; };
                            const float fL = pf(105.0f, 81.25f, 1), fA = pf(450.0f, 21.25f, 0), fF = pf(300.0f, 50.0f, 0), fD = pf(2.0f, 61.5f, 0), fO = pf(6.0f, 61.5f, 0);
                            const float wantD = 0.2f + (kOsdPalette[int(OsdCol::Dim)][0] - 0.2f) * 0.85f;
                            const bool okR = std::fabs(fL - kOsdPalette[int(OsdCol::Line)][1]) < 1e-6f && std::fabs(fA - kOsdPalette[int(OsdCol::Warn)][0]) < 1e-6f
                                             && fF == 0.2f && std::fabs(fD - wantD) < 1e-6f && fO == 0.2f;
                            swprintf(gb, 512, L"line G %.4f (ink %.4f), apex R %.4f (Warn %.4f), far %.4f, guide on %.4f (want %.4f), off %.4f", fL, kOsdPalette[int(OsdCol::Line)][1],
                                     fA, kOsdPalette[int(OsdCol::Warn)][0], fF, fD, wantD, fO);
                            check(okR, L"G4 (r) per-frame line mirror: green line, amber spike apex, far pixel unchanged, dashed 2x guide on / off", gb);
                        }
                        // G6 (s): OsdStackLabels: the value labels follow the target / range (not hard-coded): target 13.903 -> "27.8 ms" /
                        // "13.9 ms", 4.167 -> "8.3 ms" / "4.2 ms"; top 72 -> "72 fps" / "0 fps"; 7 runs inside the box; time rows; stats line text
                        {
                            float adv[kOsdAtlasGlyphs][2] = {};
                            for (auto& a : adv) { a[0] = 0.0f; a[1] = 12.0f; }   // 12 atlas px x 0.495 = 5.94 output px per glyph
                            OsdPaceStats ps; ps.fps = 71.4286; ps.low1Fps = 23.8095; ps.low01Fps = 17.8571; ps.frameMs = 19.3514; ps.jitter = 0.028041; ps.jitterLevel = 0; ps.hitches = 1;
                            std::wstring got; bool okS = true;
                            for (float tgt : { 13.903f, 4.167f }) {
                                OsdLayout ls = OsdLayoutFor({ L"head", L"row" }, adv, 48.0f, 1920, 1080, false, OsdGraphStackH(1080), 0.0f, true);
                                const OsdGraphGeom gt = OsdGraphGeomFor(ls.graphA, 5.0f * tgt, tgt, 10, 1080), gs = OsdGraphGeomFor(ls.stackBot, 72.0f, 0.0f, 10, 1080);
                                const size_t g0 = ls.glyphs.size();
                                const std::vector<std::wstring> t = OsdStackLabels(ls, adv, 48.0f, 1080, ps, gt, gs);
                                bool in = ls.runs.size() == 7;
                                for (const auto& r : ls.runs) in = in && r.x >= ls.box[0] && r.right <= ls.box[2] && r.y >= ls.box[1] && r.y + 48.0f * ls.text[2] <= ls.box[3];
                                const bool want = t.size() == 7 && (tgt > 10.0f ? t[1] == L"27.8 ms" && t[2] == L"13.9 ms" : t[1] == L"8.3 ms" && t[2] == L"4.2 ms")
                                                  && t[3] == L"-4 s-2 snow" && t[4] == L"72 fps" && t[5] == L"0 fps" && t[6] == L"-90 s-60 s-30 snow"
                                                  && t[0] == L"FPS 71   1 % low 24   0.1 % low 18   frame time 19.4 ms   jitter 2.8 %   hitches 1 in 5 s"
                                                  && ls.runs[0].first == int(g0) && ls.glyphs.size() == g0 + size_t(ls.runs.back().first + ls.runs.back().count - int(g0));
                                okS = okS && in && want;
                                for (const auto& s : t) got += s + L" | ";
                            }
                            check(okS, L"G6 (s) stacked labels: units on both axes of both graphs, values from the target / range, 7 runs inside the box, stats line", got);
                            // G7 (b): a narrow output (600 x 1080): the stats line is wider than its row -> that run alone is left out (its
                            // glyphs rolled back); the 6 axis runs stay, the first one starts at the first label glyph, glyph count consistent
                            {
                                OsdLayout ln = OsdLayoutFor({ L"head", L"row" }, adv, 48.0f, 600, 1080, false, OsdGraphStackH(1080), 0.0f, true);
                                const OsdGraphGeom gt = OsdGraphGeomFor(ln.graphA, 5.0f * 13.903f, 13.903f, 10, 1080), gs = OsdGraphGeomFor(ln.stackBot, 72.0f, 0.0f, 10, 1080);
                                const size_t g0 = ln.glyphs.size();
                                const std::vector<std::wstring> t = OsdStackLabels(ln, adv, 48.0f, 1080, ps, gt, gs);
                                const bool okN = t.size() == 6 && ln.runs.size() == 6 && t[0] == L"27.8 ms" && t[1] == L"13.9 ms" && t[2] == L"-4 s-2 snow" && t[3] == L"72 fps"
                                                 && t[4] == L"0 fps" && t[5] == L"-90 s-60 s-30 snow" && ln.runs[0].first == int(g0)
                                                 && ln.glyphs.size() == g0 + size_t(ln.runs.back().first + ln.runs.back().count - int(g0));
                                wchar_t nb[160]; swprintf(nb, 160, L"A %.0f px wide, stats row %.0f px, runs %zu, label glyphs %zu", ln.graphA[2] - ln.graphA[0],
                                                          ln.stackStats[2] - ln.graphA[0], ln.runs.size(), ln.glyphs.size() - g0);
                                check(okN, L"G7 (b) narrow output: a too-wide stats line fails alone, the 6 axis-unit runs stay (glyphs rolled back)", nb);
                            }
                        }
                        // G7 (a): OsdStackSnapFor: ONE ring snapshot shared by the stats line and graph 1, graph 2 from Seconds(), throttled at
                        // 100 ms: a second call 50 ms later = the same bytes (no rebuild), 150 ms later rebuilds with other t3 bytes, a Reset
                        // rebuilds at once; t3 = graph 1 then graph 2, graph 1 scale[2] == its t3 count; == direct OsdPaceStatsFor / BuildFrm / BuildSec
                        {
                            const double F7 = 1e7; const int64_t qe = 10000000000000LL;
                            auto lv = std::make_unique<OsdGraphLive<>>();
                            for (int k = 0; k <= 6 * 72; ++k) {
                                OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 13889u; s.kind = kOsdFrReal; lv->Feed(s, F7, 144.0, true);
                            }
                            float adv[kOsdAtlasGlyphs][2] = {};
                            for (auto& a : adv) { a[0] = 0.0f; a[1] = 12.0f; }
                            const OsdLayout ls = OsdLayoutFor({ L"head", L"row" }, adv, 48.0f, 1920, 1080, false, OsdGraphStackH(1080), 0.0f, true);
                            const int64_t n0 = qe + std::llround(5.5 * F7);
                            OsdStackSnap c;
                            auto bytes = [](const std::vector<OsdGraphGpuCol>& v) { return std::string(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(OsdGraphGpuCol)); };
                            OsdStackSnapFor(c, *lv, n0, F7, ls.graphA, ls.stackBot, 1080);
                            const std::string b1 = bytes(c.t3); const unsigned k1 = c.builds;
                            const OsdPaceStats p1 = c.pace;
                            const auto snap = lv->ring.Snapshot(lv->base.load());
                            const OsdPaceStats pd = OsdPaceStatsFor(snap, n0, F7);
                            const OsdGraphBuiltFrm fd = OsdGraphBuildFrm(snap, n0, F7, ls.graphA, 1080);
                            const OsdGraphBuiltSec sd = OsdGraphBuildSec(lv->Seconds(), ls.stackBot, 1080, true);   // G10: the stack's baseline
                            std::vector<OsdGraphGpuCol> td = fd.t3; td.insert(td.end(), sd.t3.begin(), sd.t3.end());
                            const bool direct = bytes(td) == b1 && std::memcmp(&fd.geom, &c.g1.geom, sizeof(fd.geom)) == 0 && std::memcmp(&sd.geom, &c.g2.geom, sizeof(sd.geom)) == 0
                                                && pd.n == p1.n && pd.fps == p1.fps && pd.hitches == p1.hitches;
                            const bool shape = size_t(c.g1.geom.scale[2]) == c.g1.t3.size() && c.t3.size() == c.g1.t3.size() + c.g2.t3.size() && !c.g1.t3.empty() && !c.g2.t3.empty();
                            OsdStackSnapFor(c, *lv, n0 + std::llround(0.05 * F7), F7, ls.graphA, ls.stackBot, 1080);
                            const bool reuse = c.builds == k1 && bytes(c.t3) == b1;
                            OsdLayout la = ls, lb = ls;
                            OsdStackLabels(la, adv, 48.0f, 1080, c.pace, c.g1.geom, c.g2.geom); OsdStackLabels(lb, adv, 48.0f, 1080, c.pace, c.g1.geom, c.g2.geom);
                            const bool labSame = la.glyphs.size() == lb.glyphs.size() && std::memcmp(la.glyphs.data(), lb.glyphs.data(), la.glyphs.size() * sizeof(OsdGlyphPos)) == 0 && la.runs.size() == 7;
                            OsdStackSnapFor(c, *lv, n0 + std::llround(0.15 * F7), F7, ls.graphA, ls.stackBot, 1080);
                            const bool rebuilt = c.builds == k1 + 1 && bytes(c.t3) != b1;
                            lv->Reset();
                            OsdStackSnapFor(c, *lv, n0 + std::llround(0.16 * F7), F7, ls.graphA, ls.stackBot, 1080);
                            const bool afterReset = c.builds == k1 + 2 && c.g1.t3.empty();
                            wchar_t sb[200]; swprintf(sb, 200, L"g1 %zu + g2 %zu = t3 %zu, builds %u, direct %d shape %d reuse %d labels %d rebuilt %d reset %d",
                                                      c.g1.t3.size(), c.g2.t3.size(), c.t3.size(), c.builds, int(direct), int(shape), int(reuse), int(labSame), int(rebuilt), int(afterReset));
                            check(direct && shape && reuse && labSame && rebuilt && afterReset,
                                  L"G7 (a) shared snapshot: one ring snapshot for the stats line + graph 1, graph 2 from Seconds(), 100 ms throttle reuses the same bytes, rebuilds after it and at once after a Reset", sb);
                        }
                        // G8: OsdCbFillLive's stacked path (the filter's FillOsd, stack != nullptr) == OsdLayoutFor(stacked) + OsdStackSnapFor +
                        // OsdStackLabels + OsdCbFill by hand on the same live ring; the nullptr path stays graph A (Build + OsdCbFill, no graph 2, no runs)
                        {
                            const double F7 = 1e7; const int64_t qe = 10000000000000LL;
                            auto lv = std::make_unique<OsdGraphLive<>>();
                            for (int k = 0; k <= 6 * 72; ++k) {
                                OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 13889u; s.kind = k % 3 == 0 ? kOsdFrReal : kOsdFrGen; lv->Feed(s, F7, 144.0, true);
                            }
                            float adv[kOsdAtlasGlyphs][2] = {};
                            for (auto& a : adv) { a[0] = 0.0f; a[1] = 12.0f; }
                            const std::vector<std::wstring> ln = { L"head", L"row" };
                            const int64_t n0 = qe + std::llround(5.5 * F7);
                            auto cL = std::make_unique<OsdCb>(), cH = std::make_unique<OsdCb>(), cA = std::make_unique<OsdCb>(), cR = std::make_unique<OsdCb>();
                            OsdStackSnap sL, sH; std::vector<OsdGraphGpuCol> tL, tA;
                            const bool up = OsdCbFillLive(*cL, ln, adv, 4000.0f, 48.0f, 1920u, 1080u, false, true, lv.get(), n0, F7, tL, nullptr, &sL);
                            OsdLayout lh = OsdLayoutFor(ln, adv, 48.0f, 1920, 1080, false, OsdGraphStackH(1080), 0.0f, true);
                            const OsdStackSnap& hs = OsdStackSnapFor(sH, *lv, n0, F7, lh.graphA, lh.stackBot, 1080);
                            OsdStackLabels(lh, adv, 48.0f, 1080, hs.pace, hs.g1.geom, hs.g2.geom);
                            OsdCbFill(*cH, lh, adv, 4000.0f, 48.0f, &hs.g1.geom, &hs.g2.geom);
                            const bool same = up && std::memcmp(cL.get(), cH.get(), sizeof(OsdCb)) == 0 && tL.size() == hs.t3.size() && !tL.empty()
                                              && std::memcmp(tL.data(), hs.t3.data(), tL.size() * sizeof(OsdGraphGpuCol)) == 0 && lh.runs.size() == 7 && cL->graphScale2[3] > 0.5f;
                            const bool upA = OsdCbFillLive(*cA, ln, adv, 4000.0f, 48.0f, 1920u, 1080u, false, true, lv.get(), n0, F7, tA);
                            const OsdLayout la = OsdLayoutFor(ln, adv, 48.0f, 1920, 1080, false, OsdGraphBlockH(1080));
                            const OsdGraphBuiltA ba = lv->Build(n0, F7, la.graphA, unsigned(la.graphCols), 1080);
                            OsdCbFill(*cR, la, adv, 4000.0f, 48.0f, &ba.geom);
                            const bool modeA = upA && std::memcmp(cA.get(), cR.get(), sizeof(OsdCb)) == 0 && tA.size() == ba.t3.size() && !tA.empty()
                                               && std::memcmp(tA.data(), ba.t3.data(), tA.size() * sizeof(OsdGraphGpuCol)) == 0 && cA->graphScale2[3] == 0.0f && cA->runs[0][3] == 0.0f;
                            wchar_t sb[200]; swprintf(sb, 200, L"stacked t3 %zu (g1 %zu + g2 %zu), runs %zu, builds %u; graph A t3 %zu; stacked == by hand %d, nullptr == graph A %d",
                                                      tL.size(), sL.g1.t3.size(), sL.g2.t3.size(), lh.runs.size(), sL.builds, tA.size(), int(same), int(modeA));
                            check(same && modeA, L"G8 live stacked path: OsdCbFillLive with the stack cache gives the same cbuffer (label runs included) and t3 bytes as the stacked layout + OsdStackSnapFor + OsdStackLabels + OsdCbFill by hand; without it the graph A box stays", sb);
                        }
                        // G9 (a): after a Reset (seek / resume / new file) the stacked box keeps its stats line + axis labels: the stack cache
                        // built before the Reset rebuilds on the new key; 0 frames -> 4 runs (stats, -4 s row, 0 fps, -90 s row); 0.5 s of frames
                        // (no 1 s bucket closed) -> 6 (+ the two ms labels); the first bucket closed -> 7. G9 (b): the width latch AND the stack
                        // cache together (as the filter's FillOsd): a long line then a short one keep the long box width; after the Reset the
                        // natural short width again, runs present. On runs = the first ones in the cbuffer (right > x), the rest zero.
                        {
                            const double F7 = 1e7; const int64_t qe = 10000000000000LL;
                            auto lv = std::make_unique<OsdGraphLive<>>();
                            auto feed = [&](int k0, int k1) {
                                for (int k = k0; k <= k1; ++k) { OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 13889u; s.kind = k % 3 == 0 ? kOsdFrReal : kOsdFrGen; lv->Feed(s, F7, 144.0, true); }
                            };
                            feed(0, 6 * 72);
                            float adv[kOsdAtlasGlyphs][2] = {};
                            for (auto& a : adv) { a[0] = 0.0f; a[1] = 12.0f; }
                            const std::vector<std::wstring> sh = { L"head", L"row" }, lg = { L"head", std::wstring(250, L'x') };   // 1485 px: wider than the stacked box's own minimum (907.63 px)
                            OsdStackSnap st; OsdWidthLatch wl; std::vector<OsdGraphGpuCol> t3;
                            auto cb = std::make_unique<OsdCb>();
                            auto draw = [&](const std::vector<std::wstring>& ln, double tS, OsdWidthLatch* la) {   // returns the on-run count (-1 = not the first ones)
                                std::memset(cb.get(), 0, sizeof(OsdCb));
                                OsdCbFillLive(*cb, ln, adv, 4000.0f, 48.0f, 1920u, 1080u, false, true, lv.get(), qe + std::llround(tS * F7), F7, t3, la, &st);
                                int n = 0; while (n < kOsdLabelRuns && cb->runs[n][3] > cb->runs[n][0]) ++n;
                                for (int r = n; r < kOsdLabelRuns; ++r) if (cb->runs[r][0] != 0.0f || cb->runs[r][3] != 0.0f) return -1;
                                return n;
                            };
                            auto bw = [&]() { return cb->box[2] - cb->box[0]; };
                            const int r0 = draw(lg, 6.2, &wl); const float wL = bw();
                            const int r1 = draw(sh, 6.4, &wl); const float wK = bw();
                            const int rN = draw(sh, 6.4, nullptr); const float wN = bw();
                            lv->Reset();
                            const int a0 = draw(sh, 6.5, &wl); const float wR = bw(); const float statsY = cb->runs[0][1];
                            feed(476, 511);
                            const int a1 = draw(sh, 7.12, &wl);
                            feed(512, 560);
                            const int a2 = draw(sh, 7.80, &wl);
                            const bool okA = a0 == 4 && a1 == 6 && a2 == 7 && statsY > cb->box[1];
                            const bool okB = r0 == 7 && r1 == 7 && rN == 7 && wL > wN && wK == wL && wR == wN && a0 == 4;
                            wchar_t gb[220]; swprintf(gb, 220, L"runs before %d %d %d; after Reset 0 frames %d, 0.5 s %d, first bucket %d; widths long %.2f kept %.2f natural %.2f after Reset %.2f; builds %u",
                                                      r0, r1, rN, a0, a1, a2, wL, wK, wN, wR, st.builds);
                            check(okA, L"G9 (a) after a Reset the stacked box keeps its stats line and axis labels: 4 runs with no frames, 6 before the first 1 s bucket closes, 7 after", gb);
                            check(okB, L"G9 (b) width latch + stack cache together: a shorter line keeps the long box width, the Reset clears it (natural width), label runs present", gb);
                        }
                    }
                }
                {   // P903 pause -> resume restarts graph A: 72 fps for 1 s, a 2 s pause, 1 s after (all inside the 4 s window). The deliverer's
                    // OsdGraphResetKeys (file, seek gen, Run serial): (a) first call true, same keys false, a Run bump true; (b) reset at the
                    // resume: snapshot(base) max interval < 20 ms and the plotted (t3 c0.z / c0.w of data columns) max < 30 ms; (c) sensitivity:
                    // no reset -> the 2 s interval is in the snapshot (>= 1900 ms) and plotted (> 100 ms)
                    const double F7 = 1e7; const int64_t qe = 10000000000000LL;
                    OsdGraphResetKeys keys;
                    const bool k1 = keys.Changed(3, 5, 0), k2 = keys.Changed(3, 5, 0), k3 = keys.Changed(3, 5, 1), k4 = keys.Changed(3, 5, 1);
                    const bool keysOk = k1 && !k2 && k3 && !k4;
                    auto lr = std::make_unique<OsdGraphLive<>>(); auto ln = std::make_unique<OsdGraphLive<>>();
                    OsdGraphResetKeys kr; uint32_t runSerial = 0;
                    for (int k = 0; k <= 144; ++k) {
                        const double t = k < 72 ? k / 72.0 : 2.0 + k / 72.0;   // frames 72.. after the 2 s pause
                        if (k == 72) ++runSerial;                              // Run() at the resume
                        OsdFrameSample s; s.qpc = qe + std::llround(t * F7); s.targetUs = 13889u; s.kind = kOsdFrReal;
                        if (kr.Changed(1, 1, runSerial)) lr->Reset();
                        lr->Feed(s, F7, 240.0, true); ln->Feed(s, F7, 240.0, true);
                    }
                    const int64_t nowQ = qe + std::llround(4.0 * F7);
                    auto maxGap = [&](const OsdGraphLive<>& L) { double m = 0; const auto sn = L.ring.Snapshot(L.base.load());
                        for (size_t i = 1; i < sn.size(); ++i) m = std::max(m, double(sn[i].qpc - sn[i - 1].qpc) * 1000.0 / F7); return m; };
                    const float rect[4] = { 100.0f, 100.0f, 816.0f, 200.0f };
                    auto maxPlot = [&](const OsdGraphLive<>& L) { float m = 0; const OsdGraphBuiltA b = L.Build(nowQ, F7, rect, 716u, 1080u);
                        for (const auto& g : b.t3) if (unsigned(g.c1[3]) & 1u) m = std::max({ m, g.c0[2], g.c0[3] }); return m; };
                    const double gR = maxGap(*lr), gN = maxGap(*ln); const float pR = maxPlot(*lr), pN = maxPlot(*ln);
                    // (d) a frame held in Deliver across the pause (pre-pause q0 = 1.0 s) fed right after the reset: the guard skips it
                    // (lg); reset alone (lh) plots the pause
                    auto lg = std::make_unique<OsdGraphLive<>>(); auto lh = std::make_unique<OsdGraphLive<>>();
                    const int64_t resumeQ = qe + std::llround(3.0 * F7) - 1000; int skipped = 0;
                    for (int k = 0; k <= 145; ++k) {
                        const double t = k < 72 ? k / 72.0 : k == 72 ? 1.0 : 2.0 + (k - 1) / 72.0;   // k = 72: the held frame
                        OsdFrameSample s; s.qpc = qe + std::llround(t * F7); s.targetUs = 13889u; s.kind = kOsdFrReal;
                        if (k == 72) { lg->Reset(); lh->Reset(); }
                        const int64_t rq = k >= 72 ? resumeQ : 0;
                        if (!OsdGraphResetKeys::BeforeResume(s.qpc, rq)) lg->Feed(s, F7, 240.0, true); else ++skipped;
                        lh->Feed(s, F7, 240.0, true);
                    }
                    const double gG = maxGap(*lg), gH = maxGap(*lh); const float pG = maxPlot(*lg), pH = maxPlot(*lh);
                    const bool heldOk = skipped == 1 && gG < 20.0 && pG < 30.0f && pG > 0.0f && gH >= 1900.0 && pH > 100.0f;
                    check(keysOk && gR < 20.0 && pR < 30.0f && pR > 0.0f && gN >= 1900.0 && pN > 100.0f && heldOk,
                          L"P903 pause reset: the deliverer's reset keys (file, seek, Run serial) restart graph A at a resume, so the pause is never plotted as one huge interval; without the reset it would be",
                          std::format(L"keys {}{}{}{}; reset: snapshot max {:.1f} ms, plotted max {:.1f} ms; no reset: snapshot max {:.1f} ms, plotted max {:.1f} ms; held frame: skipped {}, guard {:.1f} / {:.1f} ms, reset only {:.1f} / {:.1f} ms",
                                      k1 ? 1 : 0, k2 ? 1 : 0, k3 ? 1 : 0, k4 ? 1 : 0, gR, pR, gN, pN, skipped, gG, pG, gH, pH));
                }
                // (7) FG step-down 4x -> 3x at 2.5 s (target 10.417 -> 13.889 ms): two target runs, stepping at the first new frame's column
                std::vector<OsdFrameSample> sg;
                for (int k = -48; k < 240; ++k) sg.push_back(Fr(k / 96.0, 10417));
                const double tNew = 239 / 96.0 + 0.013889;
                for (int k = 0; tNew + k * 0.013889 <= 4.0; ++k) sg.push_back(Fr(tNew + k * 0.013889, 13889));
                auto cg = OsdGraphColumns(OsdGraphPoints(sg, Q(4.0), F, 4.0), 4.0, 640);
                const auto runs = OsdGraphTargetRuns(cg);
                const unsigned cNew = unsigned((Q(tNew) - B) / F * 160.0);
                const OsdGraphScale sgs = OsdGraphScaleFor(cg, 13.889);
                check(runs.size() == 2 && runs[0].from == 0 && runs[0].to == cNew && runs[1].from == cNew && runs[1].to == 640
                      && std::fabs(runs[0].targetMs - 10.417f) < 1e-3f && std::fabs(runs[1].targetMs - 13.889f) < 1e-3f && sgs.mult == 2.5f && cNew == 400,
                      L"P875 target line: FG 4x -> 3x at 2.5 s gives two runs (10.417 / 13.889 ms) stepping at the first new frame's column; scale from the newest target",
                      std::format(L"{} runs, step at column {}", runs.size(), cNew));
                // (8) time source: handed (q0) every 13.889 ms, presented (q1) after a varying present time (2 / 5 / 2 ms ...):
                // presented intervals follow q1; an entry without a presented time is skipped without breaking the chain
                std::vector<OsdFrameSample> sp;
                for (int k = 0; k < 6; ++k) { OsdFrameSample s = Fr(3.0 + k * 0.013889, 13889); s.presentQpc = s.qpc + (k % 2 ? 50000 : 20000);
                    s.timeSrc = uint8_t(kOsdTsHanded | (k == 3 ? 0 : kOsdTsPresented)); sp.push_back(s); }
                const auto ph = OsdGraphPoints(sp, Q(4.0), F, 4.0), pp = OsdGraphPoints(sp, Q(4.0), F, 4.0, OsdGraphTime::Presented);
                const auto ps = OsdGraphPoints(sp, Q(4.0), F, 4.0, OsdGraphTime::Shown);
                check(ph.size() == 5 && std::fabs(ph[2].ms - 13.889) < 1e-3 && pp.size() == 4 && std::fabs(pp[0].ms - 16.889) < 1e-3
                      && std::fabs(pp[1].ms - 10.889) < 1e-3 && std::fabs(pp[2].ms - 2 * 13.889) < 1e-3 && ps.empty(),
                      L"P875 time source: handed (q0) vs presented (q1) intervals; a frame without a presented time is skipped, chain kept; no shown time yet = no points",
                      std::format(L"handed {} presented {} pts", ph.size(), pp.size()));
                // ---- P876 rows (R1b-1): expected values are hand-computed literals ----
                // (9) equal fits: hand-made columns, target 10 ms: a value exactly at a step fits it, a hair above takes the next step
                auto Col = [](float v) { OsdGraphColumn k; k.minMs = k.maxMs = k.meanMs = k.lastMs = k.heldMs = v; k.count = 1; k.targetMs = 10.0f; return k; };
                auto ScaleOf = [&](float v) { std::vector<OsdGraphColumn> cc = { Col(5.0f), Col(v) }; return OsdGraphScaleFor(cc, 10.0); };
                const bool eqOk = ScaleOf(20.0f).mult == 2.5f && ScaleOf(25.0f).mult == 2.5f && !ScaleOf(25.0f).clipped && ScaleOf(25.01f).mult == 3.0f
                    && ScaleOf(30.0f).mult == 3.0f && ScaleOf(30.01f).mult == 4.0f && ScaleOf(40.0f).mult == 4.0f && ScaleOf(60.0f).mult == 6.0f
                    && ScaleOf(80.0f).mult == 8.0f && !ScaleOf(80.0f).clipped && ScaleOf(80.01f).mult == 8.0f && ScaleOf(80.01f).clipped
                    && ScaleOf(25.0f).topMs == 25.0f && ScaleOf(5.0f).mult == 2.5f;
                check(eqOk, L"P876 y scale steps 2.5 / 3 / 4 / 6 / 8x: a missed frame (2x) sits inside 2.5x; a value exactly at a step fits it, a hair above takes the next; 8x exactly is not clipped",
                      std::format(L"25 -> {}x, 25.01 -> {}x, 80.01 clipped {}", ScaleOf(25.0f).mult, ScaleOf(25.01f).mult, ScaleOf(80.01f).clipped));
                // (10) step positions with independent literals: 640 columns over 4 s = 160 per s; frames at 0.5 (x 80.0),
                // 1.003125 (160.5), 2.0015625 (320.25), 3.9984375 (639.75); the gap after 0.5 holds 600 ms (from -0.1)
                std::vector<OsdFrameSample> sx = { Fr(-0.1, 13889), Fr(0.5, 13889), Fr(1.003125, 13889), Fr(2.0015625, 13889), Fr(3.9984375, 13889) };
                auto cx = OsdGraphColumns(OsdGraphPoints(sx, Q(4.0), F, 4.0), 4.0, 640);
                check(cx[80].count == 1 && cx[80].stepFrac == 0.0f && cx[160].count == 1 && std::fabs(cx[160].stepFrac - 0.5f) < 1e-5f
                      && cx[320].count == 1 && std::fabs(cx[320].stepFrac - 0.25f) < 1e-5f && cx[639].count == 1 && std::fabs(cx[639].stepFrac - 0.75f) < 1e-5f
                      && cx[81].count == 0 && std::fabs(cx[81].heldMs - 600.0f) < 1e-3f && (cx[79].colFlags & kOsdColNoData) && !(cx[80].colFlags & kOsdColNoData),
                      L"P876 step positions: frames at 0.5 / 1.003125 / 2.0015625 / 3.9984375 s land at columns 80 / 160 / 320 / 639 with fractions 0 / 0.5 / 0.25 / 0.75",
                      std::format(L"fracs {:.4f} {:.4f} {:.4f}", cx[160].stepFrac, cx[320].stepFrac, cx[639].stepFrac));
                // (11) percentiles, nearest rank, on shuffled known sets (k x 41 mod N is a permutation: 41 is prime to 99, 100, 999, 1000);
                // drop marks are not samples
                auto Set = [](int n, int drops) { std::vector<OsdGraphPoint> v; for (int k = 0; k < n; ++k) { OsdGraphPoint p; p.ms = (k * 41) % n + 1; v.push_back(p); }
                    for (int k = 0; k < drops; ++k) { OsdGraphPoint p; p.flags = kOsdFlDropped; v.insert(v.begin() + k * 7, p); } return v; };
                const OsdGraphStats s100 = OsdGraphStatsFor(Set(100, 5), Set(100, 5)), s99 = OsdGraphStatsFor(Set(99, 0), Set(99, 0));
                const OsdGraphStats s1k = OsdGraphStatsFor(Set(1000, 3), Set(1000, 3)), s999 = OsdGraphStatsFor(Set(999, 0), Set(999, 0)), s0 = OsdGraphStatsFor({}, {});
                // P878: avg / max over 4 s, both lows over 30 s; DIFFERENT 4 s and 30 s sets so a swap of the two inputs fails:
                // 4 s = 1..100, 30 s = 1001..2000 -> avg 50.5, max 100, 1 % low 1990, 0.1 % low 1999; the 24 fps case: 4 s = 95
                // points (1..95), 30 s = 720 points (1..720) -> 1 % low 713 (rank ceil(712.8)), 0.1 % low '-'
                auto AddMs = [](std::vector<OsdGraphPoint> v, double d) { for (auto& p : v) p.ms += d; return v; };
                const OsdGraphStats sDj = OsdGraphStatsFor(Set(100, 2), AddMs(Set(1000, 4), 1000.0)), st24 = OsdGraphStatsFor(Set(95, 0), Set(720, 0));
                check(s100.n4 == 100 && s100.avgMs == 50.5 && s100.low1Ms == 99.0 && s100.maxMs == 100.0 && std::isnan(s100.low01Ms)
                      && s99.avgMs == 50.0 && s99.maxMs == 99.0 && std::isnan(s99.low1Ms) && s1k.n30 == 1000 && s1k.low1Ms == 990.0 && s1k.low01Ms == 999.0
                      && std::isnan(s999.low01Ms) && s999.low1Ms == 990.0 && std::isnan(s0.avgMs) && std::isnan(s0.maxMs)
                      && sDj.n4 == 100 && sDj.n30 == 1000 && sDj.avgMs == 50.5 && sDj.maxMs == 100.0 && sDj.low1Ms == 1990.0 && sDj.low01Ms == 1999.0
                      && st24.avgMs == 48.0 && st24.maxMs == 95.0 && st24.low1Ms == 713.0 && std::isnan(st24.low01Ms)
                      && OsdGraphStatsText(s100) == L"avg 50.50  max 100.00 ms  30 s: 1 % low 99.00  0.1 % low -" && OsdGraphStatsText(s0) == L"avg -  max - ms  30 s: 1 % low -  0.1 % low -"
                      && OsdGraphStatsText(sDj) == L"avg 50.50  max 100.00 ms  30 s: 1 % low 1990.00  0.1 % low 1999.00",
                      L"P876 / P878 percentiles: avg / max over 4 s, 1 % low and 0.1 % low over 30 s (different sets: a swap fails); 99 samples -> '-'; 24 fps (95 in 4 s, 720 in 30 s) -> 1 % low 713, 0.1 % low '-'; drops ignored",
                      OsdGraphStatsText(sDj) + L" | " + OsdGraphStatsText(st24));
                // (12) histogram: 64 px graph -> 32 bins of 1 ms on a 32 ms top; 13.0 on an edge goes up (bin 13), 12.999 -> 12,
                // 32.0 (= top) -> last bin not clipped, 40 -> last bin clipped; 95 x 20.5 -> bin 20; a drop is not counted; sum = N
                std::vector<OsdGraphPoint> ph2;
                for (double v : { 13.0, 12.999, 32.0, 40.0, 0.5 }) { OsdGraphPoint p; p.ms = v; ph2.push_back(p); }
                for (int k = 0; k < 95; ++k) { OsdGraphPoint p; p.ms = 20.5; ph2.push_back(p); }
                { OsdGraphPoint p; p.flags = kOsdFlDropped; ph2.push_back(p); }
                const OsdGraphHist hg = OsdGraphHistogram(ph2, 32.0f, OsdGraphHistBins(64.0f));
                uint32_t hsum = 0; for (uint32_t c : hg.counts) hsum += c;
                check(hg.counts.size() == 32 && hg.n == 100 && hsum == 100 && hg.counts[13] == 1 && hg.counts[12] == 1 && hg.counts[31] == 2 && hg.clipped == 1
                      && hg.counts[0] == 1 && hg.counts[20] == 95 && std::fabs(hg.len[20] - 0.974679f) < 1e-5f && std::fabs(hg.len[13] - 0.1f) < 1e-6f
                      && std::fabs(hg.len[31] - 0.141421f) < 1e-5f && hg.len[5] == 0.0f && OsdGraphHistBins(95.0f) == 47 && OsdGraphHistBins(500.0f) == 96
                      && OsdGraphHistBins(1.0f) == 1 && OsdGraphHistogram(ph2, 0.0f, 32).counts.empty(),
                      L"P876 histogram: one bin per 2 px (1..96) on A's scale, edge values go up, top and above in the last bin (above = clipped), bars sqrt(share), sum = N",
                      std::format(L"{} bins, n {}, clipped {}", hg.counts.size(), hg.n, hg.clipped));
                // (13) colours: amber over target + max(1 ms, 25 % of a refresh): 240 Hz -> 1.0417, 60 Hz -> 4.1667, 500 Hz / unknown -> 1.
                // Six 1 s columns: (0) 13.889 on its own target after a step (not amber; vs the old 10.417 it would be), step marker;
                // (1) 15.0 late (amber at 240 Hz, not at 60 Hz; purple); (2) a drop while busy (purple, busy, holds 15.0 amber);
                // (3) empty (busy carried); (4) 13.889 normal (busy ends); (5) empty
                auto Pt = [](double t, double ms, double tgt, uint8_t fl) { OsdGraphPoint p; p.t = t; p.ms = ms; p.targetMs = tgt; p.flags = fl; return p; };
                const auto cc6 = OsdGraphColumns({ Pt(0.5, 13.889, 13.889, kOsdFlStep), Pt(1.5, 15.0, 13.889, kOsdFlLate), Pt(2.5, NAN, 13.889, kOsdFlDropped | kOsdFlBusy),
                                                   Pt(4.5, 13.889, 13.889, 0) }, 6.0, 6);
                const auto y240 = OsdGraphStyles(cc6, 240.0), y60 = OsdGraphStyles(cc6, 60.0);
                // P878: purple = dropped only (the late frame in column 1 is amber, not purple). Mixed targets inside ONE column (a FG
                // step within it): col 0 = 13.0 on 10.417 then 13.889 on 13.889 -> excess 2.583 (amber at 240 Hz); col 1 = 13.889 on
                // 13.889 then 10.5 on 10.417 -> excess 0.083, not amber (column max - column target would wrongly say 3.472)
                const auto ccM = OsdGraphColumns({ Pt(0.2, 13.0, 10.417, 0), Pt(0.6, 13.889, 13.889, kOsdFlStep), Pt(1.2, 13.889, 13.889, 0),
                                                   Pt(1.6, 10.5, 10.417, kOsdFlStep) }, 2.0, 2);
                const auto yM = OsdGraphStyles(ccM, 240.0);
                const bool mixOk = ccM.size() == 2 && ccM[0].count == 2 && ccM[1].count == 2 && std::fabs(ccM[0].excessMs - 2.583f) < 1e-3f
                    && std::fabs(ccM[1].excessMs - 0.083f) < 1e-3f && yM[0].amber && !yM[1].amber && yM[0].step && yM[1].step && !yM[0].purple && !yM[1].purple;
                const bool colOk = mixOk && !y240[0].amber && y240[0].step && !y240[0].purple && !y240[0].busy && y240[1].amber && !y240[1].purple && !y240[1].step
                    && y240[2].purple && y240[2].busy && y240[2].amber && y240[3].busy && !y240[3].purple && !y240[4].busy && !y240[4].amber && !y240[5].busy
                    && !y60[1].amber && !y60[1].purple && y60[2].purple && OsdGraphSampleAmber(13.889, 10.417, 240.0) && !OsdGraphSampleAmber(13.889, 13.889, 240.0)
                    && std::fabs(OsdGraphAmberOverMs(240.0) - 1.041667) < 1e-5 && std::fabs(OsdGraphAmberOverMs(60.0) - 4.166667) < 1e-5
                    && OsdGraphAmberOverMs(500.0) == 1.0 && OsdGraphAmberOverMs(0.0) == 1.0 && !OsdGraphSampleAmber(11.0, 10.0, 0.0) && OsdGraphSampleAmber(11.01, 10.0, 0.0)
                    && !OsdGraphSampleAmber(NAN, 13.889, 240.0);
                check(colOk, L"P876 / P878 colours: amber only over the sample's own target + max(1 ms, 25 % refresh) (strict), also with two targets in one column; purple for dropped only (late = amber); step marker, busy band carried over empty columns",
                      std::format(L"amber {} {} {} {} {} {}, mixed excess {:.4f} / {:.4f}", int(y240[0].amber), int(y240[1].amber), int(y240[2].amber), int(y240[3].amber), int(y240[4].amber), int(y240[5].amber),
                                  ccM.empty() ? 0.0f : ccM[0].excessMs, ccM.size() < 2 ? 0.0f : ccM[1].excessMs));
                // (14) labels: axis "34.7" / "13.9" / "0" at the 2.5x default; clipped stall: "111" / "13.9" / "0" / "208"; one decimal
                // below 100 ms, whole ms from 100; ASCII only, within the 64 glyph slots; the time-source word per renderer
                const auto lb = OsdGraphAxisLabels(se), lc = OsdGraphAxisLabels(sc);
                size_t lcN = 0; bool ascii = true; for (const auto& s : lc) { lcN += s.size(); for (wchar_t ch : s) ascii = ascii && ch < 128; }
                for (wchar_t ch : OsdGraphStatsText(s100)) ascii = ascii && ch < 128;
                check(lb == std::vector<std::wstring>{ L"34.7", L"13.9", L"0" } && lc == std::vector<std::wstring>{ L"111", L"13.9", L"0", L"208" } && lcN <= 64 && ascii
                      && OsdGraphAxisLabel(99.94) == L"99.9" && OsdGraphAxisLabel(99.96) == L"100" && OsdGraphAxisLabel(0.0) == L"0"
                      && std::wstring(OsdGraphTimeWord(OsdGraphTimeFor(true))) == L"presented" && std::wstring(OsdGraphTimeWord(OsdGraphTimeFor(false))) == L"handed to the renderer"
                      && OsdGraphTimeFor(true) == OsdGraphTime::Presented && OsdGraphTimeFor(false) == OsdGraphTime::Handed,
                      L"P876 labels: axis top / target / 0 (+ clipped value), one decimal below 100 ms, ASCII within 64 slots; 'presented' with MPC Video Renderer, else 'handed to the renderer'",
                      lc[0] + L" " + lc[3]);
                }
            }
            check(std::fabs(OsdMaxAdvance(3840, 2160, 48.0f) - (0.9 * 3840 - 2 * 2160 * 0.015 - 2 * 0.35 * 2160 * 0.022)) < 1e-2,
                  L"P814b width guard: 90 % of the width less margins and padding", std::format(L"{:.1f}", OsdMaxAdvance(3840, 2160, 48.0f)));
            const std::wstring j = OsdJoin({ L"one", L"two", L"three" });
            const auto sp = OsdSplit(j);
            check(j == L"one\ntwo\nthree" && sp.size() == 3 && sp[2] == L"three" && OsdSplit(L"").empty(), L"P814b lines joined and split", j);
            const std::wstring bt = FitOsdLine(OsdChangeSegments(d3, [&] { OsdState b = d3; b.battery = true; return b; }(), nv, OsdWhy::Battery), one, wide);
            check(bt == L"battery saving off \u2192 on \u00B7 why: switched to battery", L"P814b change: battery has its own reason (not the display)", bt);
            const std::wstring vr = FitOsdLine(OsdChangeSegments(d3, [&] { OsdState b = d3; b.vrr = !d3.vrr; return b; }(), nv, OsdWhy::Vrr), one, wide);
            check(vr.ends_with(L"why: variable refresh (VRR) changed") && vr.starts_with(L"VRR "), L"P814b change: VRR has its own reason", vr);
            OsdVersions rv; rv.pushmpc = L"1.0.0"; rv.engine = L"PushFPS 4.5.9"; rv.runtime = L"veyra-2.2.1-nvidia"; rv.driver = L"591.44"; rv.driverVendor = L"NVIDIA";
            const std::wstring r2 = FitOsdLine(OsdVersionSegments(rv), one, wide);
            OsdVersions rv2 = rv; rv2.engine = L"Veyra 2.2.1 with PushMPC changes";
            const std::wstring r3 = FitOsdLine(OsdVersionSegments(rv2), one, wide);
            check(r2 == L"PushMPC 1.0.0 \u00B7 Veyra 2.2.1 \u00B7 PushFPS 4.5.9 \u00B7 NVIDIA driver 591.44" && r3 == L"PushMPC 1.0.0 \u00B7 Veyra 2.2.1 \u00B7 NVIDIA driver 591.44"
                  && OsdRuntimeName(L"pushfps-4.5.9").empty() && OsdRuntimeName(L"veyra-").empty(),
                  L"P814b line 2: the Veyra runtime from its manifest (once; not twice when the engine is Veyra)", r2);
            {   // P846: runtime and engine Veyra versions differ -> one labelled entry; equal -> one plain entry; the PushFPS layer when named
                OsdVersions a = rv; a.runtime = L"veyra-2.2.4-nvidia"; a.engine = L"Veyra 2.2.3 with PushMPC changes";
                const std::wstring la = FitOsdLine(OsdVersionSegments(a), one, wide);
                OsdVersions b = a; b.engine = L"Veyra 2.2.4 with PushMPC changes"; b.pushfpsLayer = L"4.7.1";
                const std::wstring lb = FitOsdLine(OsdVersionSegments(b), one, wide);
                OsdVersions p = rv; p.pushfpsLayer = L"4.7.1";   // the engine itself is PushFPS: no second PushFPS entry
                const std::wstring lp = FitOsdLine(OsdVersionSegments(p), one, wide);
                const std::wstring lan = FitOsdLine(OsdVersionSegments(a), one, 40.0);   // narrow: the label goes with the version, never "Veyra runtime"
                check(la == L"PushMPC 1.0.0 \u00B7 Veyra runtime 2.2.4 \u00B7 engine 2.2.3 \u00B7 NVIDIA driver 591.44"
                      && lb == L"PushMPC 1.0.0 \u00B7 Veyra 2.2.4 \u00B7 PushFPS 4.7.1 \u00B7 NVIDIA driver 591.44"
                      && lp == L"PushMPC 1.0.0 \u00B7 Veyra 2.2.1 \u00B7 PushFPS 4.5.9 \u00B7 NVIDIA driver 591.44"
                      && lan.find(L"runtime") == std::wstring::npos && lan.find(L"Veyra") != std::wstring::npos,
                      L"P846 line 2: Veyra runtime vs engine labelled (never two bare Veyra), PushFPS layer once", la + L" / " + lan);
            }
        }
        wprintf(L"  P814: %d failed\n", osdFails);
    }
    // ---- P583: Auto hysteresis (design notes-p579 3E): tier hold, lateral trades, route dwell ----
    int p583Fails = 0;
    {
        wprintf(L"\n[P583: FG tier hold, lateral trades, route arm/disarm dwell]\n");
        auto check = [&](bool ok, const std::wstring& what, const std::wstring& detail = L"") {
            wprintf(L"  %-74ls [%ls]%ls%ls\n", what.c_str(), ok ? L"PASS" : L"FAIL", detail.empty() ? L"" : L"  ", detail.c_str()); p583Fails += ok ? 0 : 1; };
        // truth table: lateral = FG quality and VSR level move opposite ways
        check(LateralTrade(1, 0, 3, 4) && LateralTrade(0, 1, 4, 3) && !LateralTrade(1, 1, 3, 4) && !LateralTrade(1, 0, 3, 3) && !LateralTrade(1, 2, 3, 4) && !LateralTrade(1, 0, 4, 3) && !LateralTrade(1, 1, 3, 3),
              L"P583 lateral truth table: q1L3<->q0L4 lateral; one-sided or both-same-way moves are not");
        check(!LateralApplies(false, false, false) && LateralApplies(true, false, false) && LateralApplies(false, true, false) && LateralApplies(false, false, true),
              L"P583 lateral applies only on input change, content settle or over budget");
        // replay (b): Decide alternates q1L3 / q0L4 every 20 s for 5 minutes from "room for more" (no input, no settle, on budget);
        // over budget once at minute 4 -> exactly one apply
        {
            int applies = 0, runQ = 1, runL = 3;
            for (int t = 0; t < 15; ++t) {
                const int nq = (t % 2) ? 1 : 0, nl = nq ? 3 : 4;
                const bool over = t == 12;
                if (nq == runQ && nl == runL) continue;
                if (LateralTrade(runQ, nq, runL, nl) && !LateralApplies(false, false, over)) continue;
                ++applies; runQ = nq; runL = nl;
            }
            check(applies == 1, L"P583 replay (b): q1L3<->q0L4 every 20 s for 5 min, room for more -> no apply; over budget once -> one", std::format(L"applies {}", applies));
        }
        // replay (c): the route gate flaps every 2-7 s for 60 s (fixed pseudo-random), Auto ticks every 0.5 s -> at most one apply;
        // sensitivity: the same flaps without the dwell apply many times; a steady arm after the flaps applies once, 10 s later
        {
            auto run = [&](bool dwell, double steadyAfterS, int& applies, double& lastApplyS) {
                RouteDwell rd; bool counted = false, seen = false; applies = 0; lastApplyS = -1;
                uint32_t rng = 12345u; double nextFlip = 2.0;
                for (double t = 0; t <= 80.0; t += 0.5) {
                    if (t >= nextFlip && t < steadyAfterS) { counted = !counted; rng = rng * 1103515245u + 12345u; nextFlip = t + 2.0 + double((rng >> 16) % 11) * 0.5; }
                    const bool ok = rd.Settled(counted, t * 1000.0);
                    if (counted != seen && (!dwell || ok)) { ++applies; seen = counted; lastApplyS = t; }
                }
            };
            int a1, a2, a3; double l1, l2, l3;
            run(true, 60.0, a1, l1); run(false, 60.0, a2, l2); run(true, 1e9, a3, l3);
            check(a1 <= 1 && a3 == 0 && a2 > 5, L"P583 replay (c): arm/disarm every 2-7 s for 60 s -> at most one apply (no dwell: many)",
                  std::format(L"dwell {} applies (last at {:.1f} s), no dwell {}, flapping for 80 s {}", a1, l1, a2, a3));
            RouteDwell rd; const bool early = rd.Settled(true, 0.0) || rd.Settled(true, 9999.0); const bool late = rd.Settled(true, 10000.0);
            check(!early && late, L"P583 route dwell: a state counts after exactly 10 s held");
        }
        // replay (d): knife edge. Prefer smoothness, 29.97 fps -> 4K, 240 Hz fixed (budget 28.4 ms), RTX 5090. The Medium scale at
        // which Decide (no running tier) gives up Medium is found by bisection; the cost is then swept +-0.5 ms around it for 60
        // ticks (1 s each) with the running tier fed back as the filter does -> no tier flip. Sensitivity: no running tier flips.
        {
            const Source src{ 1920, 1080, 29.97, false, 0.5 };
            Display d; d.refreshHz = 240; d.width = 3840; d.height = 2160;
            const Gpu g = Family(kRtx50, L"NVIDIA GeForce RTX 5090");
            const Settings st = Ladder();
            auto at = [&](double sc, int runQ, int runM) { Costs c; c.fgScale[kKeyVfgMed] = sc; c.fgLearned[kKeyVfgMed] = true;
                if (runQ >= 0) { c.fgRunningMethod = int(FgMethod::Vfg); c.fgRunningQ = runQ; c.fgRunningMult = runM; }
                return Decide(st, src, d, c, g); };
            const Choice c0 = at(1.0, -1, 0);
            double lo = 0.2, hi = 4.0; bool found = false;
            const Choice clo = at(lo, -1, 0), chi = at(hi, -1, 0);
            if (clo.fgMethod == FgMethod::Vfg && clo.fgQuality == 1 && !(chi.fgQuality == 1 && chi.multiplier == clo.multiplier)) {
                for (int i = 0; i < 40; ++i) { const double mid = 0.5 * (lo + hi); const Choice m = at(mid, -1, 0); if (m.fgQuality == 1 && m.multiplier == clo.multiplier) lo = mid; else hi = mid; }
                found = true;
            }
            const int M = clo.multiplier;
            // ms per scale unit at the edge: Medium pinned (LadderMed) at the same multiplier
            double msPer = 0;
            { Settings sm = LadderMed(); sm.smoother = M; Costs a; a.fgScale[kKeyVfgMed] = lo; a.fgLearned[kKeyVfgMed] = true; Costs b = a; b.fgScale[kKeyVfgMed] = lo * 1.1;
              const Choice pa = Decide(sm, src, d, a, g), pb = Decide(sm, src, d, b, g); msPer = (pb.predictedMs - pa.predictedMs) / (lo * 0.1); }
            int flipsHold = 0, flipsNone = 0, levelChanges = 0, levelApplied = 0; int runQ = 1, runM = M, runL = -1, prevNoneQ = -1, appL = -1;
            for (int t = 0; t < 60 && found && msPer > 0; ++t) {
                const double dms = (t % 2 ? 0.5 : -0.5) * (0.5 + 0.5 * ((t * 7) % 10) / 9.0);   // 0.25..0.5 ms either side
                const double sc = lo + dms / msPer;
                const Choice h = at(sc, runQ, runM);
                if (h.fgQuality != runQ) ++flipsHold;
                if (runL >= 0 && h.srLevel != runL) ++levelChanges;
                // the filter's measured-cost path: a lower level applies (paced), a higher one only with 5 % spare (room for more)
                if (appL < 0) appL = h.srLevel;
                else if (h.srLevel < appL || (h.srLevel > appL && h.predictedMs <= h.budgetMs * 0.95)) { if (h.srLevel != appL) ++levelApplied; appL = h.srLevel; }
                runQ = h.fgQuality; runM = h.multiplier; runL = h.srLevel;
                const Choice n = at(sc, -1, 0);
                if (prevNoneQ >= 0 && n.fgQuality != prevNoneQ) ++flipsNone;
                prevNoneQ = n.fgQuality;
            }
            check(found && msPer > 0 && flipsHold == 0 && flipsNone >= 30, L"P583 replay (d): knife edge +-0.5 ms around the budget for 60 s -> no tier flip with the running tier (sensitivity: without it flips)",
                  std::format(L"edge scale {:.4f} at {}x ({:.2f} ms per unit, budget {:.1f}, default q{} {}x), flips with hold {}, without {}, VSR level changes with hold {} (Decide) / {} (through the filter's 5 % spare for a raise)", lo, M, msPer, c0.budgetMs, c0.fgQuality, c0.multiplier, flipsHold, flipsNone, levelChanges, levelApplied));
            // beyond the hold: 2 ms over -> the lower tier wins; a raise gets no slack (running q0: q1 needs the plain budget)
            const double over2 = lo + 2.0 / std::max(1e-9, msPer), under02 = lo - 0.2 / std::max(1e-9, msPer), over02 = lo + 0.2 / std::max(1e-9, msPer);
            const Choice b2 = at(over2, 1, M), r1 = at(over02, 0, M), r2 = at(under02, 0, M);
            check(found && b2.fgQuality == 0 && r1.fgQuality == 0 && r2.fgQuality == 1, L"P583 tier hold bounded: 2 ms over -> Low wins; a raise from Low gets no slack (0.2 ms over stays Low, 0.2 under goes Medium)",
                  std::format(L"2 ms over q{}; from q0 at +0.2 ms q{}, at -0.2 ms q{}", b2.fgQuality, r1.fgQuality, r2.fgQuality));
            // (a) the 12-06 row 07 shape: running Medium 8x, the settle adds ~0.7 ms (Medium at 28.1 + 0.7 of 28.4) -> stays Medium
            const Choice a7 = at(lo + 0.4 / std::max(1e-9, msPer), 1, M);
            check(found && a7.fgQuality == 1 && a7.multiplier == M, L"P583 replay (a)-shape: running Medium, the plan 0.4 ms over the edge -> Medium kept at the same multiplier",
                  std::format(L"q{} {}x VSR level {} predicted {:.2f} of {:.2f} ms", a7.fgQuality, a7.multiplier, a7.srLevel, a7.predictedMs, a7.budgetMs));
        }
        wprintf(L"  P583: %d failed\n", p583Fails);
    }
    // ---- P591: the generic FG rung list (design notes-p579 3C) + per-rung late-load exemptions (3F) ----
    int p591Fails = 0;
    {
        wprintf(L"\n[P591: FG rung list (fast -> half-step -> 2X -> none), half-step cap, late-load per rung]\n");
        auto check = [&](bool ok, const std::wstring& what, const std::wstring& detail = L"") {
            wprintf(L"  %-74ls [%ls]%ls%ls\n", what.c_str(), ok ? L"PASS" : L"FAIL", detail.empty() ? L"" : L"  ", detail.c_str()); p591Fails += ok ? 0 : 1; };
        auto walk = [](RungAvail a, bool up, LadderPos from) {
            std::wstring s = std::to_wstring(LadderRank(from));
            for (int i = 0; i < 6; ++i) { const LadderPos n = up ? LadderUpList(from, a) : LadderDownList(from, a); if (n == from) break; from = n; s += L">" + std::to_wstring(LadderRank(from)); }
            return s; };
        const LadderPos full{}, none{ 2, false, false };
        // ranks: 0 full, 1 fast, 2 half, 3 2X, 4 none
        check(walk({ true, 4 }, false, full) == L"0>1>2>3>4", L"P591 down, fast on: full -> fast -> half -> 2X -> none", walk({ true, 4 }, false, full));
        check(walk({ false, 4 }, false, full) == L"0>2>3>4", L"P591 down, fast off (Ada High / VRAM / VPL / knob 0): full -> half -> 2X", walk({ false, 4 }, false, full));
        // q0 graph: FastModelWanted(quality 0) = false (held_test), so the list it gets is the fast-off one
        // q0 graph: no fast model there is held_test's FastModelWanted(quality 0) = false row; here: no fast model and no half-step
        check(walk({ false, 0 }, false, full) == L"0>3>4", L"P591 no fast model, no half-step = the old 0 -> 2X -> none", walk({ false, 0 }, false, full));
        check(walk({ true, 4 }, true, none) == L"4>3>2>1>0" && walk({ false, 4 }, true, none) == L"4>3>2>0" && walk({ true, 0 }, true, none) == L"4>3>1>0" && walk({ false, 0 }, true, none) == L"4>3>0",
              L"P591 up mirrors down (none -> 2X -> half -> fast -> full, missing rungs skipped)", walk({ true, 4 }, true, none) + L" / " + walk({ false, 4 }, true, none));
        bool same = true;   // with no half-step the list IS the P497 ladder (LadderDown / LadderUp) for every state
        for (int lv = 0; lv <= 2; ++lv) for (int r2 = 0; r2 <= (lv == 0 ? 1 : 0); ++r2) for (int av = 0; av <= 1; ++av) {
            const LadderState o = LadderDown(lv, r2 != 0, av != 0); const LadderPos n = LadderDownList({ lv, r2 != 0, false }, { av != 0, 0 });
            same &= o.level == n.level && o.rung2On == n.rung2On && !n.halfOn;
            if (lv > 0) { const LadderState u = LadderUp(lv, av != 0); const LadderPos m = LadderUpList({ lv, false, false }, { av != 0, 0 }); same &= u.level == m.level && u.rung2On == m.rung2On && !m.halfOn; }
        }
        check(same, L"P591 no half-step: the list equals the P497 LadderDown/LadderUp for every state");
        bool sent = true;   // the core still sees levels 0..3 only (the half-step is a multiplier, not a level)
        for (const LadderPos p : { LadderPos{ 0, false, false }, LadderPos{ 0, true, false }, LadderPos{ 0, false, true }, LadderPos{ 1, false, false }, LadderPos{ 2, false, false } }) {
            const int l = LadderLevelSent(LadderWanted(p.level, p.rung2On), true); sent &= l >= 0 && l <= 3 && (p.halfOn ? l == 0 : true); }
        check(sent && LadderLevelSent(3, true) == 3 && LadderLevelSent(3, false) == 0 && LadderLevelSent(2, true) == 2, L"P591 LadderLevelSent/SubmitLevel unchanged for 0..3; the half-step sends level 0");
        check(LadderHalfMult(8, true, true, true) == 4 && LadderHalfMult(4, true, true, true) == 2 && LadderHalfMult(2, true, true, true) == 0 && LadderHalfMult(7, true, true, true) == 0
              && LadderHalfMult(8, false, true, true) == 0 && LadderHalfMult(8, true, false, true) == 0 && LadderHalfMult(8, true, true, false) == 0,
              L"P591 half-step: k/2 for even k >= 4 only, Auto-owned, live path, even cadence; pinned / 2x / odd = none");
        check(LadderCapMerged(0, 0) == 0 && LadderCapMerged(0, 4) == 4 && LadderCapMerged(5, 0) == 5 && LadderCapMerged(3, 4) == 3 && LadderCapMerged(7, 4) == 4,
              L"P591 ladder cap merged with the delivery cap: lower non-zero wins (DeliveryCap untouched)");
        check(LadderMultStep(8, 4, 0, 4) && LadderMultStep(4, 8, 4, 0) && !LadderMultStep(8, 6, 0, 0) && !LadderMultStep(8, 4, 4, 4) && !LadderMultStep(8, 8, 0, 4) && !LadderMultStep(4, 6, 4, 4),
              L"P591 TryApplyLive keeps ladder position + re-trips only for a ladder half-step (down on, up off); Auto/user changes reset");
        check(HalfPendingState(8, 4, 0) == HalfPending::Wait && HalfPendingState(4, 4, 100) == HalfPending::Landed && HalfPendingState(8, 4, kHalfPendingMaxMs) == HalfPending::GiveUp,
              L"P591 half-step pending: wait for the live apply; landed; give up after 3 s (next rung)");
        check(!SwapRungAllowed(false, 1e9, false, -1) && !SwapRungAllowed(true, 9999, false, -1) && SwapRungAllowed(true, 10000, false, -1) && !SwapRungAllowed(true, 20000, true, -1)
              && !SwapRungAllowed(true, 20000, false, 2999) && SwapRungAllowed(true, 20000, false, 3000),
              L"P591 swap rungs only behind a live rung held 10 s; never during a swap or within 3 s of a retire");
        {
            const LateLoadCfg n = LateLoadFromEnv("22:10:20"), r = LateLoadFromEnv("22:10:20:persist=rung2"), h = LateLoadFromEnv("22:10:20:persist=half"), a = LateLoadFromEnv("22:10:20:persist");
            const bool parse = n.on && r.on && h.on && a.on && !LateLoadFromEnv("22:10:20:persist=x").on && !LateLoadFromEnv("22:10:20:persist=").on
                && !n.persistRung2 && !n.persistHalf && r.persistRung2 && !r.persistHalf && h.persistRung2 && h.persistHalf && a.persist && a.persistRung2 && a.persistHalf;
            auto inj = [](const LateLoadCfg& c, bool r2, bool hf) { return TestLateInject(0, 30, 25000.0, c, r2, hf); };
            const bool ex = inj(n, false, false) == 6 && inj(n, true, false) == 0 && inj(n, false, true) == 0
                && inj(r, true, false) == 6 && inj(r, false, true) == 0 && inj(h, true, false) == 6 && inj(h, false, true) == 6 && inj(a, false, true) == 6;
            check(parse && ex, L"P591 late-load per rung: persist=rung2 -> the half-step absorbs; persist=half -> 2X absorbs; persist = everywhere");
        }
        wprintf(L"  P591: %d failed\n", p591Fails);
    }
    // ---- P597: B (design notes-p579 3B): rung 2 loaded is a Decide input; each row has a sensitivity arm (a wrong input -> FAIL) ----
    int p597Fails = 0;
    {
        wprintf(L"\n[P597: rung 2 loaded keeps the running tier (B), true-cost VSR fill, autoCap under the ladder]\n");
        auto check = [&](bool ok, const std::wstring& what, const std::wstring& detail = L"") {
            wprintf(L"  %-74ls [%ls]%ls%ls\n", what.c_str(), ok ? L"PASS" : L"FAIL", detail.empty() ? L"" : L"  ", detail.c_str()); p597Fails += ok ? 0 : 1; };
        const Source src{ 1920, 1080, 29.97, false, 0.5 };
        Display d; d.refreshHz = 240; d.width = 3840; d.height = 2160;
        const Gpu g = Family(kRtx50, L"NVIDIA GeForce RTX 5090");
        auto at = [&](const Settings& st, double sc, int runQ, int runM, bool r2, int guardRun = -1) { Costs c; c.fgScale[kKeyVfgMed] = sc; c.fgLearned[kKeyVfgMed] = true;
            if (runQ >= 0) { c.fgRunningMethod = int(FgMethod::Vfg); c.fgRunningQ = runQ; c.fgRunningMult = runM; }
            c.rung2Loaded = r2; c.guardFlowRunning = guardRun; return Decide(st, src, d, c, g); };
        // the Medium edge (no running tier, no rung 2), as P583 replay (d)
        const Settings st = Ladder();
        double lo = 0.2, hi = 4.0; const Choice clo = at(st, lo, -1, 0, false), chi = at(st, hi, -1, 0, false);
        const bool found = clo.fgMethod == FgMethod::Vfg && clo.fgQuality == 1 && !(chi.fgQuality == 1 && chi.multiplier == clo.multiplier);
        for (int i = 0; i < 40 && found; ++i) { const double mid = 0.5 * (lo + hi); const Choice m = at(st, mid, -1, 0, false); if (m.fgQuality == 1 && m.multiplier == clo.multiplier) lo = mid; else hi = mid; }
        const int M = clo.multiplier;
        double msPer = 0;
        { Settings sm = LadderMed(); sm.smoother = M; Costs a; a.fgScale[kKeyVfgMed] = lo; a.fgLearned[kKeyVfgMed] = true; Costs b = a; b.fgScale[kKeyVfgMed] = lo * 1.1;
          msPer = (Decide(sm, src, d, b, g).predictedMs - Decide(sm, src, d, a, g).predictedMs) / (lo * 0.1); }
        const double sc2 = lo + 2.0 / std::max(1e-9, msPer);   // the true Medium plan 2 ms over the edge (past the 1.5 ms tier hold)
        // R1 replay (a): running q1 Mx with rung 2 loaded -> q1 Mx carried, the running guard kept
        auto r1 = [&](const Choice& x) { return x.fgMethod == FgMethod::Vfg && x.fgQuality == 1 && x.multiplier == M && x.rung2Carried && x.guardFlow; };
        const Choice withR2 = at(st, sc2, 1, M, true, 1), noR2 = at(st, sc2, 1, M, false, 1), runQ0 = at(st, sc2, 0, M, true, 1);
        check(found && msPer > 0 && r1(withR2), L"P597 R1 replay (a): running Medium + rung 2 loaded, 2 ms over -> Medium kept at the same multiplier (carried, guard kept)",
              std::format(L"{}x edge {:.4f}; with rung 2 q{} {}x L{} carried {} flow {} predicted {:.2f} of {:.2f}", M, lo, withR2.fgQuality, withR2.multiplier, withR2.srLevel, withR2.rung2Carried, withR2.guardFlow, withR2.predictedMs, withR2.budgetMs));
        check(!r1(noR2) && noR2.fgQuality == 0 && !r1(runQ0), L"P597 R1 sensitivity: same inputs without rung 2 -> Low (row FAILS); running Low + rung 2 -> no carry (row FAILS)",
              std::format(L"no rung 2: q{} {}x L{}; running q0: q{} {}x carried {}", noR2.fgQuality, noR2.multiplier, noR2.srLevel, runQ0.fgQuality, runQ0.multiplier, runQ0.rung2Carried));
        // R2: the VSR fill and the predicted plan on the TRUE Medium cost: equal to Medium pinned at Mx (no rung 2), and below a Low graph's fill
        Settings pin = LadderMed(); pin.smoother = M;
        const Choice ref = at(pin, sc2, -1, 0, false), carriedNg = at(st, sc2, 1, M, true);   // no running guard on either side (its hold is P324's)
        auto r2 = [&](const Choice& x) { return x.srLevel == ref.srLevel && std::fabs(x.predictedMs - ref.predictedMs) < 1e-6; };
        check(r2(carriedNg) && carriedNg.rung2Carried && noR2.srLevel > carriedNg.srLevel, L"P597 R2 VSR fill on the true Medium cost (= Medium pinned at the same multiplier; a Low graph fills higher)",
              std::format(L"carried L{} {:.2f} ms; reference L{} {:.2f} ms; Low graph L{}", carriedNg.srLevel, carriedNg.predictedMs, ref.srLevel, ref.predictedMs, noR2.srLevel));
        check(!r2(noR2), L"P597 R2 sensitivity: the row on the Low graph's choice FAILS", std::format(L"Low graph L{} {:.2f} ms", noR2.srLevel, noR2.predictedMs));
        // R3: Prefer visuals is unchanged by rung 2 (High running at its multiplier)
        Settings vis; vis.preset = AutoPreset::Visuals;
        const Choice v0 = at(vis, sc2, -1, 0, false); const Choice vR = at(vis, sc2, v0.fgQuality, v0.multiplier, true, 1), vN = at(vis, sc2, v0.fgQuality, v0.multiplier, false, 1);
        auto same = [](const Choice& a, const Choice& b) { return a.fgQuality == b.fgQuality && a.multiplier == b.multiplier && a.srLevel == b.srLevel && a.rung2Carried == b.rung2Carried && std::fabs(a.predictedMs - b.predictedMs) < 1e-6; };
        check(same(vR, vN) && !vR.rung2Carried, L"P597 R3 Prefer visuals: rung 2 loaded changes nothing (q, multiplier, VSR level, plan)",
              std::format(L"q{} {}x L{} {:.2f} ms", vR.fgQuality, vR.multiplier, vR.srLevel, vR.predictedMs));
        check(!same(withR2, noR2), L"P597 R3 sensitivity: the same comparison on Prefer smoothness differs (row FAILS there)");
        // R4: autoCap 4 under the ladder: 4x, and again with the running tier fed back as the filter runs it (Medium at 4x)
        auto r4 = [&](int capV) { Settings s4 = st; s4.autoCap = capV; const Choice a = at(s4, sc2, 1, M, true, 1); const Choice b = at(s4, sc2, 1, a.multiplier, true, 1); return std::pair{ a.multiplier, b.multiplier }; };
        const auto [c1, c2] = r4(4); const auto [n1, n2] = r4(0);
        check(M == 8 && c1 == 4 && c2 == 4, L"P597 R4 autoCap 4 (running Medium 8x, rung 2): 4x on two consecutive Decides (multiplier only; the quality / VSR keep is the filter's P461 block)",
              std::format(L"{}x then {}x", c1, c2));
        check(!(n1 == 4 && n2 == 4), L"P597 R4 sensitivity: autoCap 0 -> not 4x (row FAILS)", std::format(L"{}x then {}x", n1, n2));
        // ---- P603 (P591 Left b): the swap behind the live rung (Rung2SwapLatch -> Costs.rung2Loaded off), replayed 1 s ticks like the Auto loop ----
        // live(t), swapping(t), retire time (s, -1 none) -> per tick: latch and Decide's FG quality with rung2Loaded = !latch (the R1 inputs)
        // P607: the live-rung time is LiveRungAccum (as the filter: first tick dt 0, a retire = new graph zeroes it); accMode 0 = the
        // helper, 1 = the old rule (zeroed whenever the live rung is off), 2 = a 30 s gap reset; askAt = the tick of an Auto apply made
        // while latched (-1 none; it holds the latch from the next tick, as the filter sets it after the latch in the same tick)
        auto replay = [&](auto live, auto swapping, double retireAt, bool useLatch, int horizon = 20, int accMode = 0, double askAt = -1) {
            std::vector<std::pair<bool, int>> out; bool latched = false; double latchAt = -1; LiveAccum acc;
            for (int t = 0; t <= horizon; ++t) {
                const bool lv = live(t), sw = swapping(t);
                acc = LiveRungAccum(acc, lv, t ? 1000.0 : 0.0, retireAt >= 0 && t == retireAt);
                if ((accMode == 1 && !lv) || (accMode == 2 && acc.offMs >= 30000.0)) acc.onMs = 0.0;
                const double msRet = retireAt >= 0 && t >= retireAt ? (t - retireAt) * 1000.0 : -1.0;
                const double msAsk = askAt >= 0 && t > askAt ? (t - askAt) * 1000.0 : -1.0;
                const bool was = latched;
                latched = useLatch ? Rung2SwapLatch(was, lv, acc.onMs, sw, msRet, was && retireAt >= 0 && t >= retireAt && retireAt > latchAt, msAsk)
                                   : SwapRungAllowed(lv, acc.onMs, sw, msRet);
                if (latched && !was) latchAt = t;
                out.push_back({ latched, at(st, sc2, 1, M, !latched, 1).fgQuality });
            }
            return out; };
        auto on = [](int) { return true; }; auto off = [](int) { return false; };
        auto b1 = [&](const std::vector<std::pair<bool, int>>& r) { bool ok = true; for (int t = 0; t <= 20; ++t) ok &= t < 10 ? (!r[t].first && r[t].second == 1) : (r[t].first && r[t].second == 0); return ok; };
        const auto rB1 = replay(on, off, -1, true), rB1s = replay(off, off, -1, true), rB1n = replay([](int t) { return t < 9; }, off, -1, true);
        check(b1(rB1), L"P603 B1 replay: live rung on from 0 s -> Medium carried before 10 s, the Low graph (swap) from 10 s",
              std::format(L"t9 latch {} q{}; t10 latch {} q{}", rB1[9].first, rB1[9].second, rB1[10].first, rB1[10].second));
        check(!b1(rB1s) && !b1(rB1n), L"P603 B1 sensitivity: live rung off, or held only 9 s -> no swap (row FAILS)",
              std::format(L"off: t10 q{}; 9 s: t10 q{}", rB1s[10].second, rB1n[10].second));
        // B2: the swap opens at 11 s and retires at 14 s: the latch holds 10..13 s (Auto stays on the Low graph), clears at the retire
        auto swp = [](int t) { return t >= 11 && t < 14; };
        auto b2 = [&](const std::vector<std::pair<bool, int>>& r) { bool ok = !r[9].first && !r[14].first; for (int t = 10; t <= 13; ++t) ok &= r[t].first && r[t].second == 0; return ok; };
        const auto rB2 = replay(on, swp, 14, true), rB2s = replay(on, swp, 14, false);
        check(b2(rB2), L"P603 B2 the latch holds through the swap (11-13 s on the Low graph) and clears at the swap retire (14 s)",
              std::format(L"t12 latch {} q{}; t14 latch {}; t20 latch {} (live rung needs 10 s on the new graph)", rB2[12].first, rB2[12].second, rB2[14].first, rB2[20].first));
        check(!b2(rB2s), L"P603 B2 sensitivity: plain SwapRungAllowed (no latch) flips back to Medium mid-swap (row FAILS)",
              std::format(L"t12 q{}", rB2s[12].second));
        // B3: a clean return (live rung off, no swap open) before / after the latch
        const auto rB3a = replay([](int t) { return t < 5; }, off, -1, true), rB3b = replay([](int t) { return t < 12; }, off, -1, true);
        auto b3 = [&](const std::vector<std::pair<bool, int>>& a, const std::vector<std::pair<bool, int>>& b) {
            bool ok = true; for (auto& x : a) ok &= !x.first; return ok && b[11].first && !b[12].first && b[12].second == 1; };
        check(b3(rB3a, rB3b), L"P603 B3 clean return: off at 5 s -> never latched; latched at 10 s, off at 12 s with no swap -> cleared (Medium carried again)");
        check(!b3(rB3a, rB1), L"P603 B3 sensitivity: the live rung still on at 12 s -> still latched (row FAILS)");
        // ---- P607 (R-a): a load that comes and goes: the live rung on 7 s, off 35 s (past the P508 30 s re-trip window, so each entry is
        // a fresh 4 s dwell + a late burst), 1 s Auto ticks, 120 s: the summed live time reaches 10 s at 45 s (2nd entry) -> the swap ----
        {
            auto rec = [](int t) { return t % 42 < 7; };
            auto firstLatch = [](const std::vector<std::pair<bool, int>>& r) { for (size_t i = 0; i < r.size(); ++i) if (r[i].first) return int(i); return -1; };
            const auto c1 = replay(rec, off, -1, true, 120), c1Old = replay(rec, off, -1, true, 120, 1), c1Gap30 = replay(rec, off, -1, true, 120, 2);
            const int f = firstLatch(c1), fo = firstLatch(c1Old), fg = firstLatch(c1Gap30);
            check(f == 45 && c1[45].second == 0 && c1[44].second == 1, L"P607 C1 recurring load (7 s on / 35 s off): live time summed over re-entries -> the swap at 45 s (2nd entry), not endless bouncing",
                  std::format(L"latch at {} s (old reset-on-off rule: {}; 30 s gap: {})", f, fo, fg));
            check(!(fo == 45) && !(fg == 45) && fo < 0 && fg < 0, L"P607 C1 sensitivity: the old reset-on-off rule and a 30 s gap reset never swap in 120 s (row FAILS)",
                  std::format(L"old {}, gap 30 s {}", fo, fg));
            // C1b: the sum is per graph and bounded: a stalled 60 s tick adds 1.5 s, a 120 s gap and a new graph zero it
            const LiveAccum s1 = LiveRungAccum({}, true, 60000.0, false), s2 = LiveRungAccum({ 9000.0, 119000.0 }, false, 1000.0, false), s3 = LiveRungAccum({ 9000.0, 0.0 }, true, 1000.0, true);
            check(!SwapRungAllowed(true, s1.onMs, false, -1) && s2.onMs == 0.0 && s3.onMs == 1000.0 && LiveRungAccum({ 9000.0, 118000.0 }, false, 1000.0, false).onMs == 9000.0,
                  L"P607 C1b: dt clamped (a 60 s stall adds 1.5 s, no swap), off 120 s zeroes the sum (119 s keeps it), a new graph restarts it",
                  std::format(L"stall {} ms, gap {} ms, new graph {} ms", s1.onMs, s2.onMs, s3.onMs));
            check(SwapRungAllowed(true, 60000.0, false, -1), L"P607 C1b sensitivity: the unclamped 60 s tick would swap at once (row FAILS without the clamp)");
        }
        // ---- P607 (R-b): latched at 10 s, Auto applies the Low graph at 10 s, the live rung ends clean at 11 s, the swap opens only at
        // 13 s and retires at 16 s: the apply holds the latch 11..15 (Auto stays on Low), the retire clears it (latch + Decide level only) ----
        {
            auto lv11 = [](int t) { return t < 11; }; auto sw13 = [](int t) { return t >= 13 && t < 16; };
            auto c3ok = [&](const std::vector<std::pair<bool, int>>& r) { bool ok = !r[9].first && !r[16].first; for (int t = 10; t <= 15; ++t) ok &= r[t].first && r[t].second == 0; return ok; };
            const auto c3 = replay(lv11, sw13, 16, true, 20, 0, 10), c3s = replay(lv11, sw13, 16, true, 20, 0, -1);
            check(c3ok(c3), L"P607 C3 clean return after the latch, before the swap opens: the asked apply holds the latch (Low kept 11-15 s), cleared at the retire",
                  std::format(L"t11 latch {} q{}; t16 latch {}", c3[11].first, c3[11].second, c3[16].first));
            check(!c3ok(c3s), L"P607 C3 sensitivity: no apply hold (the P603 rule) -> cleared at 11 s, Decide flips back to Medium (row FAILS)",
                  std::format(L"t11 latch {} q{}", c3s[11].first, c3s[11].second));
        }
        // ---- P613 (P607 carried 3): a clean return clears the latch, but the summed live time stays: a returning load re-latches at the
        // first tick back (live 0-11 s, latched 10 s, clean 12-19 s, live again from 20 s) ----
        {
            auto ret = [](int t) { return t < 12 || t >= 20; };
            const auto r = replay(ret, off, -1, true, 25), rOld = replay(ret, off, -1, true, 25, 1);
            auto ok = [](const std::vector<std::pair<bool, int>>& v) { return v[10].first && v[11].first && !v[12].first && !v[19].first && v[20].first && v[20].second == 0; };
            check(ok(r), L"P613 R3 a returning load re-latches at the first tick back (cleared at 12 s on the clean return, latched again at 20 s, Low)",
                  std::format(L"t12 latch {}; t20 latch {} q{}", r[12].first, r[20].first, r[20].second));
            check(!ok(rOld), L"P613 R3 sensitivity: the old reset-on-off rule needs 10 s again (not latched at 20 s, row FAILS)",
                  std::format(L"t20 latch {} q{}", rOld[20].first, rOld[20].second));
        }
        // ---- P613 (Left a slice): the half-step is a live rung on the same graph: fast 0-5 s, half from 6 s -> the swap at 10 s ----
        {
            auto pos = [](int t) { return t < 6 ? LadderPos{ 0, true, false } : LadderPos{ 0, false, true }; };
            // mode 0 = LadderLiveRungOn, 1 = the old liveOn (rung 2 or an FG level only), 2 = the half counted as a new graph
            auto latchAt = [&](int mode) {
                LiveAccum acc; bool latched = false;
                for (int t = 0; t <= 20; ++t) {
                    const LadderPos p = pos(t);
                    const bool lv = mode == 1 ? (p.rung2On || p.level > 0) : LadderLiveRungOn(p);
                    acc = LiveRungAccum(acc, lv, t ? 1000.0 : 0.0, mode == 2 && t == 6);
                    latched = Rung2SwapLatch(latched, lv, acc.onMs, false, -1.0, false);
                    if (latched) return t;
                }
                return -1; };
            const int l0 = latchAt(0), lA = latchAt(1), lB = latchAt(2);
            check(l0 == 10, L"P613 L1 fast 0-5 s then the half-step: the live-rung time runs on across fast -> half (same graph, live rung) -> swap at 10 s",
                  std::format(L"latch at {} s", l0));
            check(lA != 10 && lB != 10, L"P613 L1 sensitivity: the half not counted live (old liveOn), or counted as a new graph -> not 10 s (row FAILS)",
                  std::format(L"half not live: {}; new graph: {}", lA, lB));
            // L2: no no-op half rung (k 8 under a delivery cap at 4, ladder cap off); L3: the published half frozen while the ladder cap holds
            const int h8 = LadderHalfMult(8, true, true, true);
            check(LadderHalfAvail(h8, 4, 0) == 0 && LadderHalfAvail(h8, 8, 0) == 4 && LadderHalfAvail(h8, 4, 4) == 4,
                  L"P613 L2 k 8 under a delivery cap at 4 (ladder cap off): no half rung (it would change nothing); at 8x the half is 4x; held under the ladder cap",
                  std::format(L"applied 4: {}; applied 8: {}; ladder cap 4: {}", LadderHalfAvail(h8, 4, 0), LadderHalfAvail(h8, 8, 0), LadderHalfAvail(h8, 4, 4)));
            check(h8 == 4, L"P613 L2 sensitivity: the plain LadderHalfMult(8) offers the no-op 4x rung (row FAILS on it)", std::format(L"{}", h8));
            const int f1 = LadderHalfPublished(4, 4, 4, true, true, true), f2 = LadderHalfPublished(4, 0, 8, true, true, true), fs = LadderHalfMult(4, true, true, true);
            check(f1 == 4 && f2 == 4, L"P613 L3 the published half stays 4x while the ladder cap holds (applied 4x), follows k 8 with the cap off",
                  std::format(L"cap on: {}; cap off: {}", f1, f2));
            check(fs != 4, L"P613 L3 sensitivity: recomputed from the applied 4x -> not 4 (row FAILS)", std::format(L"{}", fs));
        }
        {   // ---- P618 W5 (P613 gap 1): a keep armed by the ladder half-step (merged cap 4, delivery cap 0) clears when the latch
            // drops the ladder cap from the merge (merged 0): the keep clears, so its VSR clamp (filter ~7027) no longer applies to the swap
            // (the landing itself is read from the filter, not measured here; a clamp row needs the Left c helper)
            const int keep = LadderCapMerged(0, 4);
            const bool dropped = CapKeepCleared(keep, LadderCapMerged(0, 0));
            check(keep == 4 && dropped, L"P618 W5 latched: the ladder cap leaves the merge -> the P461 keep clears",
                  std::format(L"keep {} cleared {}", keep, dropped));
            const bool sens = CapKeepCleared(keep, LadderCapMerged(0, 4));
            check(!sens, L"P618 W5 sensitivity: the ladder cap still merged while latched -> the keep holds (row FAILS on it)", std::format(L"{}", sens));
        }
        {   // ---- P624 (FG ladder part 8, round A): the half-step helpers driven by a ladder-step simulator. Sim-owned logic = the load
            // trace (late unless applied <= half or level >= 1) and Decide = min(k, cap); every step is a call to a real helper.
            // 250 ms windows, Auto tick every 4 windows, a live apply lands landDelay windows after the ask (< 0 = never)
            struct SimCfg { bool fast = true; int landDelay = 4; double loadFrom = 2.0, loadTo = 12.0, end = 60.0; int blockLiftTicks = 0;
                            bool wrongDropRung2 = false, edgeLift = false, noGiveUp = false;
                            bool oldHalfUp = false;   // P629 0 sensitivity: half -> up after 16 clean windows always (no half re-trip damping)
                            double latchAt = -1.0; bool realSwap = false, noSticky = false, oldRetireReset = false; int retireDelay = 4; bool loadEndsAtRetire = false; };   // P629 R
            struct SimOut { int normalAtK = 0, stamps = 0, finalApplied = 0, finalCap = 0, returns = 0, landedHalf = 0; double stuckMs = 0; bool capOk = true, halfDead = false, gaveUp = false; LadderPos finalPos;
                            int changesLoad = 0; std::vector<int> holds;   // P629 0: multiplier changes under load, completed k/2 holds (windows)
                            int askW = -1, retireW = -1, maxResAsk = -1, changesAfterRetire = 0, latchedCapTicks = 0; bool keepClearedAtAsk = false, nonSwapMerged = true;
                            bool capAtRetire = false, halfAtRetire = false, pendAtRetire = false; };
            auto sim = [](const SimCfg& cfg) {
                SimOut o; const int k = 8; const RungAvail av{ cfg.fast, LadderHalfPublished(0, 0, k, true, true, true) };
                LadderCtl ctl; int applied = k, carried = 0, lastApplyCap = 0, inMult = 0, inCap = 0, inAt = -1, good = 0, lateRun = 0, prevSeen = 0, blocked = cfg.blockLiftTicks;
                bool asked = false, retired = false, latchOn = false; int holdFrom = -1;
                for (int w = 0; w <= int(cfg.end * 4); ++w) {
                    const double t = w * 0.25;
                    if (asked && !retired && w >= o.askW + cfg.retireDelay) {   // P629 R: the swap retire = a new graph (cancels an in-flight live apply)
                        retired = true; asked = false; o.retireW = w;
                        if (cfg.oldRetireReset) { ctl.pos.rung2On = false; ctl.pos.level = AdmissionNewGraph(ctl.pos.level).level; ctl.pending = false; }
                        else ctl = LadderCtlNewGraph();
                        o.capAtRetire = ctl.cap != 0; o.halfAtRetire = ctl.pos.halfOn; o.pendAtRetire = ctl.pending;
                        applied = k; carried = 0; lastApplyCap = 0; inAt = -1; good = 0; lateRun = 0;
                    }
                    if (inAt >= 0 && w >= inAt) {   // TryApplyLive
                        const int was = applied; applied = inMult;
                        const LiveApplyReset r = LadderLiveApplyReset(was != applied, LadderMultStep(was, applied, carried, inCap));
                        carried = inCap; lastApplyCap = inCap;
                        if (r.newGraph) ctl = LadderCtlNewGraph();
                        if (r.clearHist) { good = 0; lateRun = 0; }
                        if (applied == av.half && ctl.pos.halfOn) ++o.landedHalf;
                        inAt = -1;
                        if (was != applied) {
                            if (t >= cfg.loadFrom && t < cfg.loadTo) {
                                ++o.changesLoad;
                                if (applied == av.half) holdFrom = w; else if (holdFrom >= 0) { o.holds.push_back(w - holdFrom); holdFrom = -1; }
                            }
                            if (o.retireW >= 0) ++o.changesAfterRetire;
                        }
                    }
                    const bool loadOn = t >= cfg.loadFrom && t < cfg.loadTo && !(cfg.loadEndsAtRetire && retired);
                    const bool late = loadOn && !(applied <= av.half || ctl.pos.level >= 1);
                    const bool pendWas = ctl.pending;
                    ctl = LadderCtlTick(ctl, applied, cfg.noGiveUp ? 0.0 : 250.0);
                    if (pendWas && !ctl.pending && ctl.halfDead) o.gaveUp = true;
                    if (late) {
                        good = 0;
                        if (++lateRun >= 2) {
                            lateRun = 0;
                            if (cfg.wrongDropRung2) {   // the OLD list alone: rung 2 dropped the moment the half is asked
                                const LadderPos n = LadderDownList(ctl.pos, LadderAvailNow(ctl, av));
                                if (n.halfOn && !ctl.pos.halfOn && !ctl.pending) { ctl.cap = av.half; ctl.pending = true; ctl.pendingMs = 0; }
                                if (!ctl.pending || n.halfOn) ctl.pos = n;
                            } else ctl = LadderCtlDown(ctl, av, false);
                        }
                    } else {
                        lateRun = 0;
                        const int need = LadderRank(ctl.pos) == 2 && !cfg.oldHalfUp ? LadderHalfUpWins(ctl) : kRung2UpCleanWins;   // P629 0
                        if (LadderRank(ctl.pos) > 0 && ++good >= need) {
                            const LadderPos was = ctl.pos; ctl = LadderCtlUp(ctl, av); good = 0;
                            if (LadderRung2Returned(was, ctl.pos)) ++o.returns;
                        }
                    }
                    if (LadderCapSweep(ctl.pos, ctl.pending, ctl.cap)) ctl.cap = 0;
                    if (!LadderCapOk(ctl.pos, ctl.cap)) o.capOk = false;
                    if (loadOn && applied == k && LadderRank(ctl.pos) >= 1 && ctl.pos.level == 0 && !ctl.pos.rung2On) ++o.normalAtK;
                    if (!loadOn && t > cfg.loadTo && ctl.cap == 0 && !ctl.pending && LadderRank(ctl.pos) <= 1 && applied < k) o.stuckMs += 250.0;
                    if (w % 4 == 0 && inAt < 0) {   // the Auto tick: the ladder cap read ONCE
                        const int lcap = ctl.cap;
                        if (!latchOn && !retired && cfg.latchAt >= 0 && t >= cfg.latchAt && ctl.pos.halfOn && !ctl.pending) latchOn = true;   // latch with the half landed
                        const bool latched = latchOn && !retired;
                        const bool realNow = latched && cfg.realSwap && !asked;   // after the ask the new choice is the asked one (no real swap any more)
                        const LadderCapRead rd = LadderCapReadOnce(0, lcap, latched, asked && !cfg.noSticky, realNow);
                        if (latched && !cfg.realSwap && lcap > 0) { ++o.latchedCapTicks; if (rd.resolved != lcap || CapKeepCleared(lcap, rd.resolved)) o.nonSwapMerged = false; }
                        if (realNow) { asked = true; o.askW = w; o.keepClearedAtAsk = CapKeepCleared(4, rd.resolved); }
                        if (asked) o.maxResAsk = std::max(o.maxResAsk, rd.resolved);
                        const int cap = rd.resolved;
                        const int want = cap > 0 ? std::min(k, cap) : k;
                        if (want != applied && !asked) {   // a swap asked: the swap is the change (no live apply until the retire)
                            const bool up = want > applied;
                            LadderLift lift = LadderLiftApply(rd, applied, lastApplyCap, true, want);
                            if (cfg.edgeLift) { const bool e = prevSeen > 0 && lcap <= 0; lift = { e, e, e, !e }; }   // the edge version
                            bool go = true;
                            if (up && blocked > 0) { --blocked; go = false; }   // one Auto `continue` (graph age / cost wait)
                            else if (LadderAutoWaits(lift, AutoUpgradeHeld(up, false, ctl.pos.rung2On), false, false)) go = false;
                            if (go) { if (up && lift.stampAllowed) ++o.stamps; inMult = want; inCap = lcap; inAt = cfg.landDelay < 0 ? (1 << 30) : w + cfg.landDelay; }
                        }
                        prevSeen = lcap;
                    }
                }
                o.finalApplied = applied; o.finalCap = ctl.cap; o.finalPos = ctl.pos; o.halfDead = ctl.halfDead;
                return o; };
            auto line = [](const SimOut& o) { return std::format(L"normal@8 {} stamps {} final {}x cap {} rank {} stuck {:.2f} s capOk {} gaveUp {} dead {} returns {} landed {}",
                o.normalAtK, o.stamps, o.finalApplied, o.finalCap, LadderRank(o.finalPos), o.stuckMs / 1000.0, o.capOk, o.gaveUp, o.halfDead, o.returns, o.landedHalf); };
            // W1: the half lands; rung 2 (fast model) stays on until it does
            const SimOut w1 = sim({}), w1s = [&] { SimCfg c; c.wrongDropRung2 = true; return sim(c); }();
            check(w1.landedHalf >= 1 && w1.normalAtK == 0 && w1.capOk, L"P624 W1 fast -> half: rung 2 stays on until the half lands (no normal-model window at 8x); the half lands (twice: the second entry is a P629 re-trip, damped up-wait)", line(w1));
            check(w1s.normalAtK > 0, L"P624 W1 sensitivity: rung 2 dropped at the ask (old list) -> normal model at 8x under load (row FAILS)", line(w1s));
            // W2: the cap lifts after the load clears, level-triggered, past one blocked Auto tick; no upgrade stamp; no stuck multiplier
            const SimOut w2 = [&] { SimCfg c; c.blockLiftTicks = 1; return sim(c); }(), w2s = [&] { SimCfg c; c.blockLiftTicks = 1; c.edgeLift = true; return sim(c); }();
            check(w2.finalApplied == 8 && w2.finalCap == 0 && LadderRank(w2.finalPos) == 0 && w2.stamps == 0 && w2.stuckMs <= 2500.0 && w2.capOk,
                  L"P624 W2 the load clears: half -> fast lifts the cap, the lift lands past a blocked tick and P501, no upgrade stamp, back at 8x full", line(w2));
            check(w2s.stamps > 0 || w2s.stuckMs > 2500.0, L"P624 W2 sensitivity: the edge-triggered lift misses the blocked tick -> held by P501 / stamped (row FAILS)", line(w2s));
            const LadderLift dl = LadderLiftApply(LadderCapRead{}, 4, 0, true, 8);   // a DELIVERY-cap lift (no ladder cap carried) with rung 2 on
            check(!dl.bypassHeld && dl.stampAllowed && (AutoUpgradeHeld(true, false, true) && !dl.bypassHeld),
                  L"P624 W2 sensitivity: a delivery-cap lift with rung 2 on gets no bypass: P501 still holds it", std::format(L"owed {} bypass {} stamp {}", dl.owed, dl.bypassHeld, dl.stampAllowed));
            // W3: the half never lands -> give up after 3 s: the cap comes off, the half is dead, 2X takes the load
            const SimOut w3 = [&] { SimCfg c; c.landDelay = -1; c.end = 11.0; return sim(c); }(), w3s = [&] { SimCfg c; c.landDelay = -1; c.end = 11.0; c.noGiveUp = true; return sim(c); }();
            check(w3.gaveUp && w3.halfDead && w3.finalCap == 0 && w3.finalPos.level >= 1 && w3.capOk, L"P624 W3 the half never lands: give up after 3 s -> cap 0, half dead on this graph, 2X", line(w3));
            check(!(w3s.finalCap == 0 && w3s.finalPos.level >= 1), L"P624 W3 sensitivity: no give-up -> stuck at the half with the cap on (row FAILS)", line(w3s));
            // W3b: the half lands AFTER the give-up (Auto had read the cap): the level-triggered lift brings 8x back, no stamp
            const SimOut w3b = [&] { SimCfg c; c.landDelay = 14; c.blockLiftTicks = 1; return sim(c); }(), w3bs = [&] { SimCfg c; c.landDelay = 14; c.blockLiftTicks = 1; c.edgeLift = true; return sim(c); }();
            check(w3b.gaveUp && w3b.finalApplied == 8 && w3b.stamps == 0 && w3b.finalCap == 0, L"P624 W3b the half lands after the give-up: the owed lift returns 8x (no k/2 with cap 0, no stamp)", line(w3b));
            check(w3bs.stamps > 0 || w3bs.finalApplied != 8, L"P624 W3b sensitivity: edge lift -> the raise goes through the upgrade path (stamped) (row FAILS)", line(w3bs));
            // W4: the swap retire (any new graph) clears the cap, the half and the pending state
            LadderCtl h; h = LadderCtlDown(h, RungAvail{ false, 4 }, false); h = LadderCtlTick(h, 4, 250.0);
            const LadderCtl r = LadderCtlNewGraph();
            LadderCtl old = h; old.pos.rung2On = false; old.pos.level = AdmissionNewGraph(h.pos.level).level;   // the old Rung2NewGraph: rung 2 off only
            check(h.cap == 4 && h.pos.halfOn && !h.pending && r.cap == 0 && !r.pos.halfOn && !r.pending && !r.halfDead && LadderCapOk(r.pos, r.cap),
                  L"P624 W4 the swap retire clears the ladder cap, the half and the pending state (the new graph runs its own k)", std::format(L"before cap {} half {}; after cap {} half {}", h.cap, h.pos.halfOn, r.cap, r.pos.halfOn));
            check(old.cap != 0, L"P624 W4 sensitivity: the old new-graph reset (rung 2 off only) keeps the cap on the new graph (row FAILS)", std::format(L"cap {}", old.cap));
            // W6: latched; the swap asked at tick 0 (real swap), ticks 1-3 compare against the new choice (not a real swap any more)
            int capT[4], capS[4];
            for (int i = 0; i < 4; ++i) { capT[i] = LadderCapResolved(0, 4, true, i > 0, i == 0); capS[i] = LadderCapResolved(0, 4, true, false, i == 0); }
            const bool keepSwap = CapKeepCleared(4, capT[0]), keepNon = CapKeepCleared(4, LadderCapResolved(0, 4, true, false, false));
            check(capT[0] == 0 && capT[1] == 0 && capT[3] == 0 && keepSwap && !keepNon && LadderCapResolved(4, 4, true, true, true) == 4,
                  L"P624 W6 latched: a real swap drops the ladder cap until the retire (sticky ask) and clears the keep; a non-swap keeps the cap merged and the keep armed",
                  std::format(L"caps {} {} {} {}; keep cleared swap {} non-swap {}", capT[0], capT[1], capT[2], capT[3], keepSwap, keepNon));
            check(capS[1] == 4 && CapKeepCleared(4, LadderCapMerged(0, 0)), L"P624 W6 sensitivity: no sticky ask re-merges after the ask; a plain drop clears the keep on a non-swap (row FAILS)",
                  std::format(L"tick 1 cap {}", capS[1]));
            // W7 (Left c): position + re-trips across a half-step live apply; the landing is not a return from rung 2
            LadderCtl f; f.pos = { 0, true, false };
            f = LadderCtlDown(f, RungAvail{ true, 4 }, false);
            const LiveApplyReset lr = LadderLiveApplyReset(true, LadderMultStep(8, 4, 0, 4)), lrs = LadderLiveApplyReset(true, LadderMultStep(8, 4, 4, 4));
            const LadderPos bef = f.pos; const LadderCtl kept = lr.newGraph ? LadderCtlNewGraph() : f; const LadderCtl land = LadderCtlTick(kept, 4, 250.0);
            const LadderCtl reset = lrs.newGraph ? LadderCtlNewGraph() : f;
            check(f.pending && bef.rung2On && bef.halfOn && !lr.newGraph && lr.clearHist && lr.routeHold && land.pos.halfOn && !land.pos.rung2On && !LadderRung2Returned(bef, land.pos),
                  L"P624 W7 a half-step live apply keeps position (and re-trips: no new graph), clears history; Landed is not a return from rung 2",
                  std::format(L"newGraph {} landed half {} rung2 {} returned {}", lr.newGraph, land.pos.halfOn, land.pos.rung2On, LadderRung2Returned(bef, land.pos)));
            check(reset.pos.halfOn == false && (bef.rung2On && !land.pos.rung2On), L"P624 W7 sensitivity: counted as a new graph -> half lost; the old 'rung 2 went off' return rule would stamp the landing (row FAILS)",
                  std::format(L"reset half {}", reset.pos.halfOn));
            // Left c clamp: the swap behind the half lands Low L4 (keep cleared by the resolved cap); sens: plain merge keeps the keep -> L1
            const int keepFor = 4;
            const bool clr = CapKeepCleared(keepFor, LadderCapResolved(0, 4, true, true, true)), clrS = CapKeepCleared(keepFor, LadderCapMerged(0, 4));
            const int l4 = CapKeepSrClamp(!clr, true, 4, 1), l1 = CapKeepSrClamp(!clrS, true, 4, 1);
            check(l4 == 4, L"P624 Left c the swap behind the half-step: the keep clears -> VSR L1 -> L4 lands", std::format(L"L{}", l4));
            check(l1 == 1, L"P624 Left c sensitivity: the ladder cap still merged -> the keep clamps the swap at L1 (row FAILS)", std::format(L"L{}", l1));
            // ---- P629 (FG ladder part 8a: the P624 advisor review fixes; notes-p629) ----
            // 0: a 60 s load only the half absorbs: re-entering the half soon after leaving it upward is a re-trip (16 -> 64 -> 120 windows)
            auto holdsTxt = [](const SimOut& o) { std::wstring s; for (int h : o.holds) s += std::format(L"{} ", h); return s; };
            auto grow = [](const SimOut& o) { for (size_t i = 1; i < o.holds.size(); ++i) if (o.holds[i] < o.holds[i - 1]) return false; return true; };
            const SimOut f0 = [&] { SimCfg c; c.loadTo = 62.0; c.end = 70.0; return sim(c); }(), f0s = [&] { SimCfg c; c.loadTo = 62.0; c.end = 70.0; c.oldHalfUp = true; return sim(c); }();
            const bool f0ok = f0.changesLoad <= 8 && grow(f0), f0sok = f0s.changesLoad <= 8 && grow(f0s);
            check(f0ok && f0.capOk, L"P629 0 a load only the half absorbs: half re-entries are damped (<= 8 multiplier changes in 60 s, the k/2 holds grow)",
                  std::format(L"changes {} holds(win) {}", f0.changesLoad, holdsTxt(f0)));
            check(!f0sok && f0s.changesLoad >= 12, L"P629 0 sensitivity: no half re-trip damping -> 8x/4x flips about every 5 s (row FAILS)",
                  std::format(L"changes {} holds(win) {}", f0s.changesLoad, holdsTxt(f0s)));
            // R: the sim's latch + swap retire; W4 / W6 on the trace (latch at 6 s with the half held, real swap, retire 8 windows later)
            auto latchCfg = [](bool real) { SimCfg c; c.latchAt = 6.0; c.realSwap = real; c.loadTo = 30.0; c.loadEndsAtRetire = true; c.retireDelay = 6; c.end = 30.0; return c; };
            const SimOut r4 = sim(latchCfg(true)), r4s = [&] { SimCfg c = latchCfg(true); c.oldRetireReset = true; return sim(c); }();
            check(r4.askW >= 0 && r4.retireW >= 0 && !r4.capAtRetire && !r4.halfAtRetire && !r4.pendAtRetire && r4.changesAfterRetire == 0 && r4.finalApplied == 8 && r4.capOk,
                  L"P629 R W4 on the trace: the swap retire clears cap / half / pending; the new graph holds k with no further change",
                  std::format(L"ask w{} retire w{} cap {} half {} changes after {} final {}x", r4.askW, r4.retireW, r4.capAtRetire, r4.halfAtRetire, r4.changesAfterRetire, r4.finalApplied));
            check(r4s.retireW >= 0 && r4s.changesAfterRetire > 0, L"P629 R W4 sensitivity: the old reset (rung 2 off only) keeps the cap -> an 8x -> 4x drop with no late window (row FAILS)",
                  std::format(L"changes after retire {} cap at retire {}", r4s.changesAfterRetire, r4s.capAtRetire));
            const SimOut r6n = sim(latchCfg(false)), r6s = [&] { SimCfg c = latchCfg(true); c.noSticky = true; return sim(c); }();
            check(r4.maxResAsk == 0 && r4.keepClearedAtAsk && r6n.latchedCapTicks > 0 && r6n.nonSwapMerged && r6n.askW < 0,
                  L"P629 R W6 on the trace: latched + real swap -> resolved cap 0 from the ask to the retire, keep cleared; latched non-swap -> merged, keep armed",
                  std::format(L"max resolved ask..retire {} keep cleared {}; non-swap ticks {} merged {}", r4.maxResAsk, r4.keepClearedAtAsk, r6n.latchedCapTicks, r6n.nonSwapMerged));
            check(r6s.maxResAsk > 0, L"P629 R W6 sensitivity: no sticky ask -> a tick after the ask re-merges the ladder cap (row FAILS)", std::format(L"max resolved {}", r6s.maxResAsk));
            // L: the lift reads the RAW ladder cap: latched + swap asked resolves to 0, which must not read as "lift owed" at k/2
            const LadderCapRead lr4 = LadderCapReadOnce(0, 4, true, true, false);
            const LadderLift lOk = LadderLiftApply(lr4, 4, 4, true, 8), lBad = LadderLiftApply(LadderCapRead{ lr4.resolved, lr4.resolved }, 4, 4, true, 8);
            check(lr4.raw == 4 && lr4.resolved == 0 && !lOk.owed && !lOk.bypassHeld && lOk.stampAllowed, L"P629 L latched + swap asked, ladder cap 4 at k/2: the raw read -> no lift owed",
                  std::format(L"raw {} resolved {} owed {}", lr4.raw, lr4.resolved, lOk.owed));
            check(lBad.owed && lBad.bypassHeld, L"P629 L sensitivity: the resolved cap fed to the lift -> 'lift owed' under load (row FAILS)", std::format(L"owed {}", lBad.owed));
            // B: a backstop while the half is pending clears the cap; 2X -> up re-asks the half (pending, timer from 0)
            const RungAvail bav{ true, 4 };
            LadderCtl b; b.pos = { 0, true, false }; b = LadderCtlDown(b, bav, false);
            const bool bPend = b.pending && b.cap == 4;
            LadderCtl bOld = b; bOld.pos = { LadderDownBackstop(bOld.pos.level).level, false, false }; bOld.pending = false; bOld.pendingMs = 0.0;   // the P624 backstop
            b = LadderCtlDown(b, bav, true);
            const bool bMid = b.cap == 0 && !b.pending && b.pos.level == 1 && LadderCapOk(b.pos, b.cap);
            b = LadderCtlUp(b, bav); bOld = LadderCtlUp(bOld, bav);
            const LadderLift bLand = LadderLiftApply(LadderCapRead{}, 4, 4, true, 8);   // cost: an ask already in flight lands at 4 with the cap off
            check(bPend && bMid && b.pos.halfOn && b.pending && b.pendingMs == 0.0 && b.cap == 4 && LadderCapOk(b.pos, b.cap) && bLand.owed,
                  L"P629 B backstop during a pending half: the cap clears; 2X -> up re-asks the half with the give-up timer; an in-flight landing is lifted",
                  std::format(L"mid cap {} level {}; up half {} pending {} cap {}; in-flight lift owed {}", bMid ? 0 : -1, 1, b.pos.halfOn, b.pending, b.cap, bLand.owed));
            check(bOld.pos.halfOn && !bOld.pending && bOld.cap == 4, L"P629 B sensitivity: the P624 backstop keeps the cap -> 2X -> half capped with no give-up timer at 8x (row FAILS)",
                  std::format(L"half {} pending {} cap {}", bOld.pos.halfOn, bOld.pending, bOld.cap));
            // ---- P630 (FG ladder part 8b decisions 1 and 2; notes-p630) ----
            // (1) the rate-change cost step during a pending half = backstop-class (LadderCtlBackstopTo)
            LadderCtl r1; r1.pos = { 0, true, false }; r1 = LadderCtlDown(r1, bav, false);   // pending half, cap 4
            LadderCtl r1Old = r1; r1Old.pos = { 2, false, false }; r1Old.pending = false; r1Old.pendingMs = 0.0;   // the old direct m_fgLevel = 2 (cap kept)
            r1 = LadderCtlBackstopTo(r1, 2);
            LadderCtl r1Land; r1Land.pos = { 0, false, true }; r1Land.cap = 4; r1Land = LadderCtlBackstopTo(r1Land, 1);   // a landed half
            check(r1.pos.level == 2 && r1.cap == 0 && !r1.pending && r1Land.pos.level == 1 && r1Land.cap == 4 && LadderCapOk(r1Land.pos, r1Land.cap),
                  L"P630 1 rate-change cost step during a pending half: the cap clears (backstop-class); a landed half keeps its cap at 2X",
                  std::format(L"pending: level {} cap {}; landed: level {} cap {}", r1.pos.level, r1.cap, r1Land.pos.level, r1Land.cap));
            r1Old = LadderCtlUp(r1Old, bav); r1Old = LadderCtlUp(r1Old, bav);   // none -> 2X -> "half" with the old cap still held
            check(r1Old.pos.halfOn && !r1Old.pending && r1Old.cap == 4, L"P630 1 sensitivity: the direct level write keeps a pending half's cap -> back up to a capped half with no give-up timer (row FAILS)",
                  std::format(L"half {} pending {} cap {}", r1Old.pos.halfOn, r1Old.pending, r1Old.cap));
            // (2) the flush up with a held cap lands on the half (the fit was measured at k/2)
            LadderCtl f2; f2.pos = { 1, false, false }; f2.cap = 4;
            LadderCtl f2Old = f2; f2Old.pos = { 0, false, false };   // the old m_fgLevel = 0
            f2 = LadderCtlFlushUp(f2);
            LadderCtl f2None; f2None.pos = { 2, false, false }; f2None = LadderCtlFlushUp(f2None);
            check(f2.pos.halfOn && f2.cap == 4 && LadderCapOk(f2.pos, f2.cap) && f2None.pos == LadderPos{} && f2None.cap == 0,
                  L"P630 2 flush up with a held cap: lands on the half, cap kept (cap ok); no cap: full groups as before",
                  std::format(L"half {} cap {}; no cap: level {}", f2.pos.halfOn, f2.cap, f2None.pos.level));
            check(!LadderCapOk(f2Old.pos, f2Old.cap), L"P630 2 sensitivity: the old flush lands on full with the cap on (cap invariant broken, row FAILS)",
                  std::format(L"cap ok {}", LadderCapOk(f2Old.pos, f2Old.cap)));
            // ---- P640 (decisions 3 and 4; notes-p640) ----
            // (3) an owed cap lift skips only P501 and the failed-upgrade blocks; every other wait holds it
            const LadderLift l3 = LadderLiftApply(LadderCapRead{}, 4, 4, true, 8), l3Plain = LadderLiftApply(LadderCapRead{}, 4, 0, true, 8);
            const LadderLift l3Old = { l3.owed, false, false, true };   // the chain without the bypass
            check(l3.owed && !l3.stampAllowed && !LadderAutoWaits(l3, true, true, false) && LadderAutoWaits(l3Plain, true, false, false)
                  && LadderAutoWaits(l3Plain, false, true, false),
                  L"P640 3 owed cap lift: passes P501 held + the failed-upgrade block, stamps nothing; a plain raise still waits on each",
                  std::format(L"owed {} stamp {} waits {}", l3.owed, l3.stampAllowed, LadderAutoWaits(l3, true, true, false)));
            check(LadderAutoWaits(l3Old, true, true, false), L"P640 3 sensitivity: the chain without the bypass holds the owed lift (row FAILS)",
                  std::format(L"waits {}", LadderAutoWaits(l3Old, true, true, false)));
            check(LadderAutoWaits(l3, false, false, true), L"P640 3 known limit (by construction, not a sensitivity arm): the 0.95-budget wait still holds an owed lift",
                  std::format(L"waits {}", LadderAutoWaits(l3, false, false, true)));
            // (4) realSwap = the trial is not live-able (same graph at the running multiplier, multiplier <= built)
            struct TS { int multiplier = 0, method = 0; };
            auto sg = [](const TS& a, const TS& b) { return a.multiplier == b.multiplier && a.method == b.method; };   // multiplier first, like SameGraph
            const TS c4{ 4, 1 };
            const bool lowerSame = LadderTrialIsSwap(c4, TS{ 2, 1 }, 8, sg), upToBuilt = LadderTrialIsSwap(c4, TS{ 8, 1 }, 8, sg),
                       aboveBuilt = LadderTrialIsSwap(c4, TS{ 8, 1 }, 4, sg), otherMethod = LadderTrialIsSwap(c4, TS{ 4, 2 }, 8, sg);
            check(!lowerSame && !upToBuilt && aboveBuilt && otherMethod,
                  L"P640 4 realSwap: a lower or up-to-built multiplier on the same graph is live (no swap); above built or another method is a swap",
                  std::format(L"lower {} upToBuilt {} aboveBuilt {} otherMethod {}", lowerSame, upToBuilt, aboveBuilt, otherMethod));
            const bool lowerPlain = !(sg(TS{ 2, 1 }, c4) && 2 <= 8);
            check(lowerPlain, L"P640 4 sensitivity: plain SameGraph without the multiplier substitution calls a live lower multiplier a swap (row FAILS)",
                  std::format(L"swap {}", lowerPlain));
        }
        // ---- P603: Prefer visuals carry, R3 made real: a running High multiplier ABOVE Visuals' pick, over budget, rung 2 loaded ----
        {
            Settings vis; vis.preset = AutoPreset::Visuals;
            const Choice v0 = at(vis, sc2, -1, 0, false);
            auto atV = [&](int runM, bool r2, bool all) { Costs c; c.fgScale[kKeyVfgMed] = sc2; c.fgLearned[kKeyVfgMed] = true;
                c.fgRunningMethod = int(FgMethod::Vfg); c.fgRunningQ = v0.fgQuality; c.fgRunningMult = runM; c.rung2Loaded = r2 || all; c.guardFlowRunning = 1;
                return Decide(vis, src, d, c, g); };
            int runM = 0; Choice off0, on0;
            for (int m = v0.multiplier + 1; m <= 8 && !runM; ++m) { off0 = atV(m, false, false); on0 = atV(m, true, false);
                if (!(off0.fgQuality == v0.fgQuality && off0.multiplier == m)) runM = m; }
            auto line = [](const Choice& x) { return std::format(L"q{} {}x L{} {:.2f}/{:.2f} carried {}", x.fgQuality, x.multiplier, x.srLevel, x.predictedMs, x.budgetMs, x.rung2Carried); };
            check(runM > 0 && v0.fgQuality == 2 && on0.fgQuality == v0.fgQuality && on0.multiplier == runM && on0.rung2Carried && on0.srLevel >= off0.srLevel && off0.multiplier < runM,
                  L"P603 R3 real: Visuals running High above its pick, over budget: rung 2 loaded keeps q, multiplier and VSR level (no rung 2: steps down)",
                  std::format(L"pick {}; running {}x: no rung 2 {} | rung 2 {}", line(v0), runM, line(off0), line(on0)));
            const Choice uOff = atV(v0.multiplier, false, false), uOn = atV(v0.multiplier, true, false);
            check(!(uOn.multiplier == v0.multiplier && uOn.rung2Carried) && uOff.multiplier == uOn.multiplier && uOff.srLevel == uOn.srLevel, L"P603 R3 sensitivity: running at Visuals' own pick (under budget): the same row FAILS (no carry, no difference)",
                  std::format(L"no rung 2 {} | rung 2 {}", line(uOff), line(uOn)));
        }
        wprintf(L"  P597: %d failed\n", p597Fails);
    }
    // ---- VRR2: the probe rows that need the filter (the pure NVIDIA policy rows: logic_test module "vrr", tests/contract/vrr.cpp) ----
    int vrrFails = 0;
    {
        auto check = [&](bool ok, const wchar_t* what, const std::wstring& detail = L"") { wprintf(L"  %-74ls [%ls]%ls%ls\n", what, ok ? L"PASS" : L"FAIL", detail.empty() ? L"" : L"  ", detail.c_str()); vrrFails += ok ? 0 : 1; };
        // ---- VRR-R2: the Windows portable routes' probe decided through pm::vrr (D1 window, D2 capability, D4 vendor) ----
        {
            using namespace pm::vrr;
            auto nv = [](bool possible, bool caps, bool running, int m, int r) { WinProbeFacts f; f.known = true; f.windowKnown = true; f.nvPossible = possible; f.nvCaps = caps; f.nvRunning = running; f.mode = m; f.request = r; return f; };
            const int capsOnly = ToInt(DecideWin(nv(false, true, false, 2, 2), false).active), p22w = ToInt(DecideWin(nv(true, true, false, 2, 2), false).active),
                      p11w = ToInt(DecideWin(nv(true, true, false, 1, 1), false).active), p11f = ToInt(DecideWin(nv(true, true, false, 1, 1), true).active),
                      run22 = ToInt(DecideWin(nv(false, false, true, 2, 2), false).active), p00 = ToInt(DecideWin(nv(true, true, false, 0, 0), true).active);
            check(capsOnly == 0 && p22w == 1 && p11w == 0 && p11f == 1 && run22 == 1 && p00 == 0,
                  L"VRR-R2 D2 NVIDIA: monitor capability alone -> 0 (was 1); possible 2/2 windowed 1; 1/1 windowed 0, fullscreen 1; running 1; off 0",
                  std::format(L"caps-only {} 2/2w {} 1/1w {} 1/1fs {} running {} 0/0 {}", capsOnly, p22w, p11w, p11f, run22, p00));
            auto amd = [](bool sup, bool usable, bool on) { WinProbeFacts f; f.known = true; f.windowKnown = true; f.amd = true; f.amdSupported = sup; f.amdUsable = usable; f.amdOn = on; return f; };
            const VrrView amdMode = DecideWin(amd(true, false, false), true);
            const int aFs = ToInt(DecideWin(amd(true, true, true), true).active), aWin = ToInt(DecideWin(amd(true, true, true), false).active), aOff = ToInt(DecideWin(amd(true, true, false), true).active),
                      aMode = ToInt(amdMode.active), unk = ToInt(DecideWin(WinProbeFacts{}, true).active);
            check(aFs == 1 && aWin == 0 && aOff == 0 && aMode == 0 && amdMode.how.find(L"display mode") != std::wstring::npos && unk == -1,
                  L"VRR-R2 AMD: on + fullscreen 1; windowed 0; off 0; not usable in the mode 0; no driver answer -> unknown",
                  std::format(L"fs {} win {} off {} mode {} ('{}') unknown {}", aFs, aWin, aOff, aMode, amdMode.how, unk));
            const uint16_t vN = VendorFromDeviceId(L"PCI\\VEN_10DE&DEV_2B85&SUBSYS_00000000"), vA = VendorFromDeviceId(L"pci\\ven_1002&dev_744c"),
                           vI = VendorFromDeviceId(L"PCI\\VEN_8086&DEV_E20B"), v0 = VendorFromDeviceId(L"ROOT\\BasicDisplay");
            check(vN == kVenNvidia && vA == kVenAmd && vI == kVenIntel && v0 == 0 && NvidiaFirst(vN) && NvidiaFirst(0) && !NvidiaFirst(vA) && !NvidiaFirst(vI),
                  L"VRR-R2 D4 vendor: adapter device ID -> NVIDIA / AMD / Intel / none; NVAPI first only for NVIDIA or unknown",
                  std::format(L"{:04X} {:04X} {:04X} {:04X}", vN, vA, vI, v0));
            const uintptr_t pick = PickPlayerWindow({ { 1, false, false, 9000000 }, { 2, true, true, 8000000 }, { 3, true, false, 100 }, { 4, true, false, 2000 }, { 5, true, false, 0 } }),
                            none = PickPlayerWindow({ { 1, false, false, 9000000 }, { 2, true, true, 8000000 } });
            check(pick == 4 && none == 0 && PortableFullscreen(1, false) && !PortableFullscreen(0, true) && PortableFullscreen(-1, true) && !PortableFullscreen(-1, false),
                  L"VRR-R2 D1 window: largest visible, not minimized window of the process; none -> primary; host fullscreen flag wins, unknown -> window covers",
                  std::format(L"pick {} none {}", pick, none));
            WinProbeFacts nw = nv(true, true, false, 1, 1); nw.windowKnown = false;
            const VrrView vw = DecideWin(nw, false);
            const std::wstring line = VrrLogLine(DecideWin(nv(true, true, false, 1, 1), false), L"the test display");
            const std::wstring want = L"VRR: NVIDIA G-SYNC capable yes, on yes, covers no, active no on the test display; G-SYNC is fullscreen-only and the player is windowed";
            check(vw.how.ends_with(L"assumed primary display)") && line == want, L"VRR-R2 log: no window -> says primary display assumed; one line per probe",
                  std::format(L"'{}' | '{}'", vw.how, line));
            // VRR-R3: the filter's ProbeVrr and the portable DecideWin share NvCapable: all 8 possible / caps / running
            // combinations x scope 1/1 and 2/2 x windowed / fullscreen give the same answer on both routes
            int agree = 0, capsAlone = -1;
            for (int b = 0; b < 8; ++b)
                for (int m : { 1, 2 })
                    for (bool fs : { false, true }) {
                        const bool pos = (b & 1) != 0, cap = (b & 2) != 0, run = (b & 4) != 0;
                        VrrProbe fp; fp.mode = m; fp.request = m; VrrDecide(fp, NvCapable(pos, cap, run), run, fs);
                        const int portable = ToInt(DecideWin(nv(pos, cap, run, m, m), fs).active);
                        agree += (fp.active ? 1 : 0) == portable;
                        if (b == 2 && m == 2 && fs) capsAlone = portable;
                    }
            check(agree == 32 && capsAlone == 0 && NvCapable(true, false, false) && NvCapable(false, false, true) && !NvCapable(false, true, false),
                  L"VRR-R3 one rule: filter and portable routes agree on all 32 cases; monitor capability alone -> fixed refresh on both",
                  std::format(L"agree {}/32 caps-alone fs 2/2 {}", agree, capsAlone));
        }
        wprintf(L"  VRR2: %d failed\n", vrrFails);
        // info only: every DRS entry point the writer needs resolves on this machine (pointers only, no session, no write)
        wprintf(L"  VRR2 info: NVAPI DRS entry points for the G-SYNC writer resolved: %ls; restore-default (id from the NVAPI SDK): %ls\n", nvp::Load().ok() ? L"all" : L"NOT all (or no NVIDIA driver)",
                nvp::Load().restoreDefault ? L"resolved" : L"missing");
    }
    Display real = QueryDisplay(PlayerWindow());
    wprintf(L"this machine's primary display: %ls %.3f Hz %ux%u HDR %d VRR %d (%ls)\n", real.name.c_str(), real.refreshHz, real.width, real.height, real.hdr, real.vrr, real.vrrHow.c_str());
    return learnFails || routeFails || p71Fails || osdFails || p583Fails || p591Fails || p597Fails || vrrFails ? 1 : 0;
}
