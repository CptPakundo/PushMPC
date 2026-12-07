// Headless check of the Auto rules (no GPU): prints the decision for a few sources, displays and GPU families.
#include "../src/PushMpcAuto.h"
#include "../src/PushMpcLearned.h"
#include "../src/PushMpcExtras.h"
#include "../src/PushMpcShows.h"
#include "../src/PushMpcAdmission.h"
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
#include <cstddef>
#include "../../pushmpc/include/pushmpc/PushCoreGrain.h"   // P499: MakeConsts (merge levels 0 = passthrough)
#include <cstdio>
#include <cstring>
#include <chrono>
#include <bit>
#include <random>
#include <limits>
#include <map>
using namespace pm;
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
            RegBase() = L"Software\\PushMPC-auto_test";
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
            RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\PushMPC-auto_test");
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
            RegBase() = L"Software\\PushMPC";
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
            check(offsetof(PushCoreSettings, extMask) == PUSHCORE_SETTINGS_SIZE_GRAIN && sizeof(PushCoreSettings) == PUSHCORE_SETTINGS_SIZE_EABI
                  && PUSHCORE_SETTINGS_SIZE_GRAIN == 128u && PUSHCORE_SETTINGS_SIZE_EABI == 192u
                  && PUSHCORE_FEATURE2_EABI == 2u && (PUSHCORE_FEATURE2_EABI & PUSHCORE_FEATURE2_GRAIN) == 0 && PUSHCORE_EXT_ALL == 2047u,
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
                  && ea::ClampMask(PUSHCORE_EXT_ALL | 0x80000000u, PUSHCORE_SETTINGS_SIZE_EABI) == PUSHCORE_EXT_ALL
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
                for (uint32_t f : { kRtx50, kRtx40, kRtx30, kRtx20, kGtx }) { Gpu a = Family(f, L"x"), b = a; b.available |= 1u << kCapVfg; nv = nv && FgOrder(a) == FgOrderFamily(a) && FgOrder(b) == FgOrderFamily(b); }
                check(nv && MaxMultiplier(FgMethod::Vfg, Family(kRtx50, L"x")) == VfgCeiling() && VfgCeiling() > 8, L"DirectML VFG: NVIDIA orders and VFG ceiling unchanged (above 8x, sensitivity arm)");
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
    Display real = QueryDisplay(PlayerWindow());
    wprintf(L"this machine's primary display: %ls %.3f Hz %ux%u HDR %d VRR %d (%ls)\n", real.name.c_str(), real.refreshHz, real.width, real.height, real.hdr, real.vrr, real.vrrHow.c_str());
    return learnFails || routeFails || p71Fails || osdFails ? 1 : 0;
}
