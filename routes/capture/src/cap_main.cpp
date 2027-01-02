// SPDX-License-Identifier: GPL-3.0-or-later
// pushmpc-capture: PushMPC's capture mode for Linux and macOS, for players PushMPC cannot plug into (Flathub Celluloid,
// Stremio, browsers, QuickTime Player, Infuse, ...). The player's window is captured (cap_source.h), its frames are
// played back on the player's own timeline a fixed delay later (cap_core.h Timeline: the 3:2 judder of a 24 fps video
// on a 60 Hz screen is gone), and every screen refresh shows its own moment: a generated frame between two real ones
// (frame generation, Smoother) on the engine Auto picks, upscaled to the window by NIS / FSR1 on the GPU engine, in a
// window right over the player that lets every click through.
//   Engines (Auto): Linux: nvl (NVIDIA Video Effects: VFG, RTX VSR, the optical-flow tier; behind its own probe and the
//   RTX 30 self-test), else ml (PushFlow / RIFE through pmml, when its runtime is installed), else the portable GPU
//   engine on Vulkan (NVIDIA optical flow as a block-matcher candidate where the device has it), else the CPU engine.
//   macOS: apple (VideoToolbox frame interpolation), else the GPU engine on
//   MoltenVK, else the CPU engine.
// Copy-protected video (a black capture) makes capture mode step aside and say why once. Lip sync: --audio-conf writes
// the measured delay into an mpv-based player's mpv.conf (a marked block, removed again on exit).
// --trial: one trial of the engines without a film, for the runner that measures this PC (engine_trial.h).
// Tests: --no-present --dump out.y4m --frames N (no window: the frames go to the file at --display-hz), --selftest
// (the GPU engine on a synthetic clip, no window, no capture).
#include "../../../base/env.h"   // the one environment reader
#include "../../../engine/include/pushmpc/engine_trial.h"
#include "../../../logic/measure/pacing.h"   // the one pacing record of every route
#include "../../../platform/gpu/nvidia/cuda_there.h"   // CudaLack
#include "../../../platform/os/live_show.h"   // what plays, for the app and the status text
#include "../../../platform/store/engine_costs.h"   // PlayerPreset
#include "../../../platform/store/settings_watch.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <unistd.h>
#include "cap_core.h"
#include "cap_engines.h"
#include "../../../base/bounded_calls.h"   // EnginesAway, also the end of the program while a call of an engine stands
#include "cap_gpu.h"
#include "cap_over.h"
#include "cap_platform.h"
#include "cap_vk.h"
#include "platform.h"   // the stored settings, the log folder (routes/vapoursynth/src)

namespace pmc {

const char* const kMacPermissionMessage =
    "PushMPC capture mode needs your permission to see the player's window. Open System Settings > Privacy & Security > "
    "Screen & System Audio Recording, turn on \"PushMPC Capture\", then start capture mode again.";

namespace {

std::atomic<bool> g_stop{ false };
void OnSignal(int) { g_stop = true; }

FILE* g_log = nullptr;
bool g_verbose = false;
void Log(const char* fmt, ...)
{
    char b[2048];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof(b), fmt, a);
    va_end(a);
    std::fprintf(stderr, "pushmpc-capture: %s\n", b);
    if (g_log) { std::fprintf(g_log, "%.3f %s\n", Now(), b); std::fflush(g_log); }
}

// ------------------------------------------------------------------------------------------------ the y4m dump
class Y4m {
public:
    ~Y4m() { if (m_f) std::fclose(m_f); }
    bool Open(const std::string& path, int w, int h, int bits, double hz)
    {
        m_f = std::fopen(path.c_str(), "wb");
        if (!m_f) return false;
        std::fprintf(m_f, "YUV4MPEG2 W%d H%d F%d:1000 Ip A1:1 %s\n", w, h, int(std::lround(hz * 1000)), bits > 8 ? "C420p10 XYSCSS=420P10" : "C420jpeg");
        m_w = w; m_h = h; m_bits = bits;
        return true;
    }
    void Write(const I420& p)
    {
        if (!m_f || p.w != m_w || p.h != m_h || (p.bits > 8) != (m_bits > 8)) return;
        std::fputs("FRAME\n", m_f);
        std::fwrite(p.y.data(), 1, p.y.size(), m_f);
        std::fwrite(p.u.data(), 1, p.u.size(), m_f);
        std::fwrite(p.v.data(), 1, p.v.size(), m_f);
    }
    bool IsOpen() const { return m_f != nullptr; }
private:
    FILE* m_f = nullptr;
    int m_w = 0, m_h = 0, m_bits = 8;
};

// ------------------------------------------------------------------------------------------------ the engines
// one of: the GPU pipeline (frames stay on the GPU) or a host pipeline (nvl / cpu / ml / apple)
struct Engines {
    std::unique_ptr<GpuPipeline> gpu;
    std::unique_ptr<HostPipeline> host;
    std::string name, desc;
    Ask ask;                          // what it was opened for
    int smoother = PM_SMOOTHER_OFF;   // as it runs: a k-step engine has its grid
    bool captured = false;            // no engine: the pictures as they came
    bool less = false, blind = false;   // ChangeOver's
    static Engines Captured(const Ask& a) { Engines e; e.host = CapturedPictures(); e.name = "none"; e.ask = a; e.captured = true; return e; }
    explicit operator bool() const { return gpu || host; }
    bool Idle() { return !gpu || gpu->Idle(); }
    bool Stands() const { return !captured && host && host->Engine()->Stands(); }
    void StandIn() { host->StandIn(); name = "none"; captured = true; smoother = PM_SMOOTHER_OFF; }
    static bool Back(const std::string& engine) { return !pm::EnginesAway::Is(engine); }
    int Later() const { return gpu ? gpu->Later() : host ? host->Later() : 0; }
    void Rate(double fps) { if (fps <= 0) return; if (gpu) gpu->Rate(fps); else if (host) host->Rate(fps); }   // the film's, as it is seen: how long its grain removal may take
    pm::live::Lack Lack() const { return gpu ? gpu->GrainLack() : host ? host->GrainLack() : pm::live::Lack{}; }
    std::vector<uint64_t> Frames() const { return gpu ? gpu->Frames() : host ? host->Frames() : std::vector<uint64_t>{}; }
    std::vector<uint64_t> Discs() const { return gpu ? gpu->Discontinuities() : host ? host->Discontinuities() : std::vector<uint64_t>{}; }
    uint64_t Generated() const { return gpu ? gpu->Generated() : host ? host->Generated() : 0; }
    int Steps() const { return host && host->Engine() ? host->Engine()->Steps() : 0; }
    std::optional<pm::PortableAsk> Plan(const std::string& preset, int vrr) const { return gpu ? gpu->Plan(preset, vrr) : host && host->Engine() ? host->Engine()->Plan(preset, vrr) : std::nullopt; }
    pm::live::Facts Facts(double fps, double hz, int chosen) const
    {
        const bool own = host && host->Engine()->EnhancesReal();   // that engine picks its size itself
        return PlanFacts(name, ask.w, ask.h, gpu ? gpu->OutW() : own ? 0 : ask.w, gpu ? gpu->OutH() : own ? 0 : ask.h, fps, chosen, hz);
    }
};

// the engine for what is asked, on any thread (cap_over.h); none: err. hostOut: no window, the pictures go into a file
Engines OpenEngines(const Ask& ask, const std::string& want, Vk* vk, const Options& o, bool hostOut, std::string& err)
{
    const auto& [w, h, bits, pq, outW, outH, hdrOut, hz, smoother, settings, fps] = ask; (void)settings;
    Engines e; e.ask = ask;
    pm::PlayerPreset::Is(pmvs::LoadPortableSettings().preset);   // the engines' looks at other programs count by it
    std::vector<std::string> order;
    if (want == "auto") {
#ifdef __APPLE__
        order = { "apple", "gpu", "cpu" };
#else
        order = { "nvl", "ml", "gpu", "cpu" };   // NVIDIA Video Effects first where they run (RTX 30 after its self-test)
#endif
    } else {
        order = { want };
        if (want != "cpu") order.push_back(want == "gpu" ? "cpu" : "gpu"), order.push_back("cpu");
    }
    std::string why;
    auto note = [&](const std::string& n, const std::string& w) { why += (why.empty() ? "" : "; ") + n + ": " + w; };
    for (const std::string& n : order) {
        if (n == "nvl" && want == "auto" && !NvlAvailable(nullptr)) continue;
        if (n == "ml" && want == "auto" && !MlInstalled()) continue;
        if (n == "apple" && want == "auto" && !AppleAvailable(nullptr)) continue;
        if (n == "gpu") {
            if (!vk || !vk->dev) { note(n, "no Vulkan device"); continue; }
            auto g = std::make_unique<GpuPipeline>();
            GpuRequest r;
            r.w = w; r.h = h; r.outW = outW; r.outH = outH; r.upscaler = o.upscaler; r.hostOut = hostOut; r.bits = bits; r.pq = pq; r.hudLock = o.hudLock; r.fps = fps; r.hz = hz; r.smoother = smoother;
            r.log = [](const std::string& line) { Log("%s", line.c_str()); }; if (g_verbose) r.detail = r.log;
            std::string d, ge;
            if (!g->Open(*vk, r, d, ge)) { note(n, ge); continue; }
            e.gpu = std::move(g); e.name = "gpu"; e.desc = d;
        } else {
            EngineRequest r;
            r.w = w; r.h = h; r.displayHz = hz; r.smoother = smoother; r.displayW = outW; r.displayH = outH;
            r.bits = bits; r.pq = pq; r.hdrOut = hdrOut; r.hudLock = o.hudLock; r.processor = order.front() == "cpu";
            std::string he;
            auto eng = OpenHostEngine(n, r, he);
            if (!eng) { note(n, he); continue; }
            e.desc = eng->Describe(); e.less = eng->Less();
            e.host = std::make_unique<HostPipeline>(std::move(eng), r, [](const std::string& line) { Log("%s", line.c_str()); });
            if (pmvs::LoadPortableSettings().grain.on) Log("%s", e.host->GrainLine().c_str());
            e.name = n;
        }
        if (n != order.front()) Log("engine %s instead of %s (%s)", n.c_str(), order.front().c_str(), why.c_str());
        pm::TellRoute(pm::EnginePart(pm::store::StoredSettings(), pm::kRouteCapture), n == "nvl" ? pm::kRouteNvl : pm::kRouteCapture, [](const std::string& line) { Log("%s", line.c_str()); });
        const int steps = e.Steps();   // 1: upscaling only (nvl without frame generation)
        e.smoother = smoother != PM_SMOOTHER_AUTO || steps == 0 ? smoother : steps == 1 ? PM_SMOOTHER_OFF : std::clamp(steps, 2, 8);
        return e;
    }
    err = "no engine can run here (" + why + ")";
    return {};
}

// ------------------------------------------------------------------------------------------------ the self-test
// the GPU engine through the capture pipeline on a synthetic moving square (no window, no capture); then the CPU engine
int SelfTest(const Options& o)
{
    const int W = 320, H = 180;
    auto frame = [&](int k, std::vector<uint8_t>& px) {
        px.assign(size_t(W) * H * 4, 40);
        for (int y = 60; y < 120; ++y)
            for (int x = 40 + 8 * k; x < 100 + 8 * k; ++x) { uint8_t* p = &px[(size_t(y) * W + x) * 4]; p[0] = 30; p[1] = 200; p[2] = 230; p[3] = 255; }
    };
    auto centre = [&](const I420& pic) {   // the bright square's horizontal centre (luma above mid grey)
        double sx = 0, n = 0;
        for (int y = 0; y < pic.h; ++y) for (int x = 0; x < pic.w; ++x) if (pic.y[size_t(y) * pic.w + x] > 120) { sx += x; n += 1; }
        return n > 0 ? sx / n : -1.0;
    };
    int fails = 0;
    Vk vk;
    std::string err;
    if (!vk.CreateInstance({}, err) || !vk.CreateDevice(VK_NULL_HANDLE, o.vulkanDevice, true, err)) {
        Log("selftest: no Vulkan device (%s): the GPU engine is skipped", err.c_str());
    } else {
        Log("selftest: Vulkan device %s%s", vk.name.c_str(), vk.cpuDevice ? " (software)" : "");
        GpuPipeline g;
        GpuRequest r; r.w = W; r.h = H; r.upscaler = "off"; r.hostOut = true;
        std::string d;
        if (!g.Open(vk, r, d, err)) { Log("selftest: FAIL GPU engine: %s", err.c_str()); ++fails; }
        else {
            std::vector<uint8_t> px[2];
            for (int k = 0; k < 2 && !fails; ++k) {
                frame(k, px[k]);
                SourceFrame f;
                f.width = W; f.height = H; f.fmt = PixFmt::BGRX; f.ptr = px[k].data(); f.pitch = W * 4;
                if (!g.Add(uint64_t(k), k == 0, f, err)) { Log("selftest: FAIL upload: %s", err.c_str()); ++fails; }
            }
            I420 out;
            Pick p; p.valid = true; p.a = 0; p.b = 1; p.t = 0.5f;
            if (!fails && !g.Show(p, nullptr, &out, err)) { Log("selftest: FAIL generate: %s", err.c_str()); ++fails; }
            if (!fails) {
                const double c = centre(out);   // frame 0: 69.5, frame 1: 77.5; halfway 73.5
                Log("selftest: GPU engine halfway frame: square centre %.2f (want 73.5)", c);
                if (std::fabs(c - 73.5) > 2.0) { Log("selftest: FAIL the generated frame is not halfway"); ++fails; }
            }
            g.Poll();
        }
    }
    EngineRequest er; er.w = W; er.h = H; er.displayHz = 60; er.smoother = PM_SMOOTHER_AUTO;
    std::string why;
    if (auto cpu = OpenHostEngine("cpu", er, why)) {
        HostPipeline hp(std::move(cpu));
        for (int k = 0; k < 2; ++k) {
            std::vector<uint8_t> px;
            frame(k, px);
            I420 pic;
            ToI420(px.data(), W * 4, W, H, PixFmt::BGRX, pic, *pm::RowCrew::Of(1));
            hp.Add(uint64_t(k), k == 0, std::move(pic));
        }
        Pick p; p.valid = true; p.a = 0; p.b = 1; p.t = 0.5f;
        const I420* out = hp.Get(p, err);
        const double c = out ? centre(*out) : -1;
        Log("selftest: CPU engine halfway frame: square centre %.2f (want 73.5)", c);
        if (!out || std::fabs(c - 73.5) > 2.0) { Log("selftest: FAIL CPU engine"); ++fails; }
    } else {
        Log("selftest: FAIL CPU engine: %s", why.c_str()); ++fails;
    }
    {   // NVIDIA Video Effects: what the probe finds (no driver: a clean refusal, the next engine runs)
        std::string nv;
        const bool on = NvlAvailable(&nv);
        Log("selftest: nvl: %s (%s)", on ? "available" : "not available", nv.c_str());
    }
    Log("selftest: %s", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}

// ------------------------------------------------------------------------------------------------ the run
int List()
{
    std::vector<WindowInfo> w;
    std::string err;
    bool ok = false;
#if defined(__APPLE__)
    ok = ListMacWindows(w, err);
#elif defined(PMC_HAVE_X11)
    if (pm_env("DISPLAY")) ok = ListX11Windows(w, err);
    else err = "no X display";
#endif
    if (!ok) {
        std::printf("%s\n", pm_env("WAYLAND_DISPLAY") ? "On Wayland, capture mode asks for the window in your desktop's own picker (no list needed)." : err.c_str());
        return pm_env("WAYLAND_DISPLAY") ? 0 : 2;
    }
    for (auto& x : w) std::printf("%-12llu %5dx%-5d %-28s %s\n", static_cast<unsigned long long>(x.id), x.w, x.h, x.owner.c_str(), x.title.c_str());
    return 0;
}

int Run(const Options& o)
{
    if (o.list) return List();
    if (o.selftest) return SelfTest(o);
    if (!o.audioConf.empty()) ClearAudioDelay(o.audioConf);   // a part that a crash left there
    // the one Enable gate (system_store.h), before the settings, the source, Vulkan and every engine probe
    if (!pm::store::Enabled(pm::kRouteCapture)) { Log("PushMPC is off (Enable = 0): nothing is captured or shown"); return 0; }

    const auto smootherNow = [&o] { return o.smoother >= 0 ? o.smoother : pmvs::LoadPortableSettings().smoother; };
    pm::RouteId watched = pm::kRouteCapture;
    std::optional<pm::StoredWatch> set(std::in_place, watched);   // the user's changes, of the engine that runs
    pm::StoredWatch draws(pm::kRouteCapture);   // ... and what the screen draws of them by itself, whichever that is
    const auto engines = [&set] { return pm::EnginePart(set->Last(), pm::kRouteCapture); };   // without what the screen draws (routes[].hostDraws)
    pm::Settings asked = engines();

    // ---- the source
    std::unique_ptr<Source> src;
    bool x11src = false;
#if defined(__APPLE__)
    src = MakeSckSource(o);
#else
    const bool wayland = pm_env("WAYLAND_DISPLAY") && *pm_env("WAYLAND_DISPLAY");
    const bool xdisp = pm_env("DISPLAY") && *pm_env("DISPLAY");
    bool usePortal = o.portal || o.monitor || (wayland && !o.x11 && !o.pick);
#ifndef PMC_HAVE_PORTAL
    usePortal = false;
#endif
#ifdef PMC_HAVE_X11
    if (!usePortal && xdisp) { src = MakeX11Source(o); x11src = true; }
#endif
#ifdef PMC_HAVE_PORTAL
    if (!src && (usePortal || !xdisp)) src = MakePortalSource(o);
#endif
    (void)xdisp;
#endif
    if (!src) { Log("no way to capture a window here (this build has neither X11 nor the screen-capture portal)"); return 2; }
    std::string err;
    (void)x11src;
    if (!src->Start(err)) { Log("%s", err.c_str()); return 3; }
    Log("capturing %s", src->Describe().c_str());

    // ---- the presenter and the Vulkan device
    std::unique_ptr<Presenter> pres;
    if (o.present) {
#if defined(__APPLE__)
        pres = MakeMacPresenter(o, src->Window());
#else
#ifdef PMC_HAVE_X11
        if (x11src) pres = MakeX11Presenter(o, src->Window());
#endif
#ifdef PMC_HAVE_WAYLAND
        if (!pres && wayland) pres = MakeWaylandPresenter(o);
#endif
#ifdef PMC_HAVE_X11
        if (!pres && xdisp) pres = MakeX11Presenter(o, 0);   // the portal on an X11 desktop: full screen
#endif
#endif
        if (!pres) { Log("no way to show the picture here (no X11 or Wayland display)"); return 2; }
        if (!pres->Create(err)) { Log("%s", err.c_str()); return 4; }
    }
    auto vk = std::make_unique<Vk>();
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    bool vkOk = vk->CreateInstance(pres ? pres->InstanceExtensions() : std::vector<const char*>{}, err);
    if (vkOk && pres) { surface = pres->Surface(vk->inst, err); vkOk = surface != VK_NULL_HANDLE; }
    if (vkOk) vkOk = vk->CreateDevice(surface, o.vulkanDevice, o.allowCpuVulkan || (pres == nullptr && o.engine == "gpu"), err);
    if (!vkOk) {
        if (pres) { Log("capture mode needs Vulkan to show its picture: %s", err.c_str()); return 4; }
        Log("no Vulkan device (%s): host engines only", err.c_str());
    } else {
        Log("Vulkan device: %s%s%s", vk->name.c_str(), vk->cpuDevice ? " (software)" : "", vk->dmabuf ? ", dma-buf import" : "");
    }
    double hz = o.displayHz > 0 ? o.displayHz : pres ? pres->RefreshHz() : 0;
    if (hz <= 0) { hz = 60; if (pres) Log("the screen's refresh rate is not known: 60 Hz assumed"); }
    if (pres) Log("showing on %s", pres->Describe().c_str());

    std::unique_ptr<Screen> screen;
    if (pres && vkOk) {
        int w = 0, h = 0;
        pres->Size(w, h);
        screen = std::make_unique<Screen>();
        // HDR where the window can show it (macOS EDR displays, Wayland with the compositor's colour management):
        // an HDR10 swapchain, RTX Video HDR on, HDR captures kept HDR; else SDR. X11 stays SDR.
        std::string hdrWhy;
        const bool hdrWanted = pres->HdrCapable(hdrWhy);
        if (hdrWanted) pres->SetHdr(true);
        if (!screen->Init(vk.get(), surface, w, h, hdrWanted, err)) { Log("the screen: %s", err.c_str()); return 4; }
        if (screen->Hdr()) {
            Log("HDR: on (HDR10, BT.2020 PQ; SDR pictures at %d nits)", int(Screen::kSdrWhite));
            Log("HDR capture: %s", src->SetHdr(true) ? "on (10-bit BT.2020 PQ)" : "off (this source captures SDR)");
        } else {
            if (hdrWanted) pres->SetHdr(false);
            Log("HDR: off, SDR (%s)", hdrWanted ? screen->HdrWhy().c_str() : hdrWhy.c_str());
        }
    }

    Y4m dump;
    ChangeOver<Engines> over([&o, on = vkOk ? vk.get() : nullptr, file = !screen](const Ask& a, std::string& why) { return OpenEngines(a, o.engine, on, o, file, why); }, !screen);
    Engines& eng = over.Runs();
    Timeline tl;
    Keeping keeping;   // whether the engine keeps up with the screen
    Protected prot;
    I420 outPic;
    const std::shared_ptr<pm::RowCrew> crew = pm::RowCrew::Of(0);   // the captured pictures' own passes, on the threads the processor's engine has; none is started before a picture needs it
    pm_pacing_run pacing{};   // only the hand-off is known: the swapchain tells neither when a picture is due nor when it was shown, and a file has no due time
    uint64_t lastPrint = 0, inFrames = 0, dupFrames = 0, shown = 0, presented = 0, drainCuts = 0;
    // new pictures as they arrive (repeats left out): the source's real cadence, which the timeline's fitted rate does
    // not show (a frame the player dropped is just a gap in the fit). CI's capture runs check it before the motion check.
    uint64_t newPics = 0;
    double firstNew = 0, lastNew = 0;
    uint64_t lastFp = 0;
    bool haveFp = false, hidden = false;
    double start = Now(), lastStats = start, audioAt = 0, nextTick = start;
    int audioMs = -1;
    int rc = 0, changes = 0;
    double askedAt = start; uint64_t shownThen = 0;   // when the engine that is on its way was asked for
    pm::live::Showing live;   // for the app, and the status text over the picture (Screen::Lay)
    double judged = 0;                  // ... and the one the engine was opened for (Ask::fps)
    double told = 0;                    // the source's rate as it was said: only once the timeline is full
    int phases = 0;                     // ... and how the pictures were chosen then: a late film, or one this PC cannot make every refresh's picture for, has fewer
    const auto say = [&] {
        if (!screen || !eng) return;
        phases = keeping.Smoother(eng.smoother);
        pm::live::Facts f = over.Says(told, hz, phases);
        if (hidden) f.off = L"this video cannot be captured, it is most likely copy-protected";
        live.Say(f);
    };
    std::optional<std::string> asCame;   // as it was said: why the captured pictures show
    OnEnd(OnSignal);
#ifdef SIGPIPE
    std::signal(SIGPIPE, SIG_IGN);
#endif

    const auto askFor = [&](int w, int h, int bits, bool pq) {
        Ask a; a.w = w; a.h = h; a.bits = bits; a.pq = pq; a.hz = hz; a.smoother = smootherNow(); a.settings = changes; a.fps = judged;
        if (screen) { a.outW = screen->Width(); a.outH = screen->Height(); a.hdrOut = screen->Hdr(); }
        return a;
    };
    const auto again = [&](double after) {   // the same pictures, another window, screen or setting
        const Ask was = over.Asked();
        if (was.w) { over.Want(askFor(was.w, was.h, was.bits, was.pq), Now() + after); askedAt = Now(); shownThen = shown; }
    };
    // the film's rate is seen, or another film's: the engine opens again only where Auto's enlarging comes or goes with it. Not while another one is on its way: that one is asked when it runs
    const auto fit = [&] { if (told > 0 && eng.gpu && over.Asked() == eng.ask && eng.gpu->OtherAt(told)) { judged = told; Log("a film of %.2f pictures a second: the engine opens again, for its enlarging", told); again(0); } };
    const auto step = [&] {   // false: no engine can run here
        std::string no; const bool on = over.Step(Now(), no);
        if (!no.empty()) Log("%s%s", !on ? "" : eng.captured || (over.Next() && over.Next()->captured) ? "the captured pictures go on as they come: " : "the running engine goes on: ", no.c_str());
        if (const std::string note = over.Note(); !note.empty()) Log("%s", note.c_str());
        if (auto now = over.Captured(); now != asCame) { asCame = std::move(now); say(); }
        Engines* const next = over.Next(); tl.later = std::max(eng.Later(), next ? next->Later() : 0);
        return on;
    };
    const auto ran = [&] {   // another engine shows the pictures from here
        const std::string preset = pmvs::LoadPortableSettings().preset;
        keeping.Open(preset, hz, eng.ask.smoother == PM_SMOOTHER_AUTO && !eng.captured && !eng.Steps(), Now(), [](const std::string& line) { Log("%s", line.c_str()); },
                     eng.Plan(preset, ScreenFollows(o.fullscreen ? 1 : -1)), screen != nullptr);   // an engine of fixed steps makes them all at once
        if (eng.captured) { Log("the captured pictures are shown as they came until an engine is there"); return; }
        eng.Rate(told);
        Log("engine: %s (%s), smoother %s", eng.name.c_str(), eng.desc.c_str(), eng.smoother == PM_SMOOTHER_AUTO ? "Auto" : eng.smoother == PM_SMOOTHER_OFF ? "off" : ("x" + std::to_string(eng.smoother)).c_str());
        Log("it took over %.0f ms after it was asked for, %llu pictures were shown meanwhile", (Now() - askedAt) * 1000, static_cast<unsigned long long>(shown - shownThen));
        if (!o.dump.empty() && !dump.IsOpen()) {
            const int dw = eng.gpu ? eng.gpu->OutW() : eng.ask.w, dh = eng.gpu ? eng.gpu->OutH() : eng.ask.h;
            if (!dump.Open(o.dump, dw, dh, eng.ask.bits, hz)) Log("cannot write %s", o.dump.c_str());
        }
        if (const pm::RouteId route = eng.name == "nvl" ? pm::kRouteNvl : pm::kRouteCapture; route != watched) { set.emplace(route); watched = route; asked = engines(); }
        say(); fit(); live.Lacks(pm::CudaLack(o.engine == "auto" || o.engine == "nvl"));
    };
    // a captured picture into one engine; false: err
    const auto feed = [&](Engines& e, uint64_t idx, bool disc, SourceFrame f) {
        if (e.gpu) { if (e.gpu->Add(idx, disc, f, err)) return true; f.Release(); err = "GPU engine: " + err; return false; }
        if (!f.ptr) { f.Release(); err = "the captured picture is not readable by the CPU"; return e.blind = e.captured; }   // as it came it cannot be shown: the last picture stays
        I420 pic; ToI420(f.ptr, f.pitch, f.width, f.height, f.fmt, pic, *crew); f.Release();
        e.host->Add(idx, disc, std::move(pic)); e.blind = false;
        return true;
    };

    while (!g_stop) {
        // ---- the window
        if (pres) {
            bool resized = false;
            if (!pres->Pump(resized)) { Log("closed"); break; }
            if (resized && screen) {
                int w = 0, h = 0;
                pres->Size(w, h);
                if (!screen->Resize(w, h, err)) { Log("the screen: %s", err.c_str()); rc = 5; break; }
                if (eng.gpu || eng.captured) again(over.kSettle);   // the upscaling target follows
            }
        }
        if (const double now = o.displayHz > 0 || !pres ? 0 : pres->RefreshHz(); now > 0 && now != hz) {   // moved to another screen, or that one's mode changed
            Log("the screen shows %.3f pictures a second now, it was %.3f", now, hz);
            hz = now; keeping.Screen(hz, Now()); say();
            if (!eng.gpu) again(over.kSettle);   // the other engines plan their pictures by it
        }
        std::string why;
        if (!src->Alive(why)) { Log("%s", why.c_str()); break; }
        if (set && set->Changed() && !(std::exchange(asked, engines()) == asked)) {   // the user's change: off ends the capture, anything an engine reads opens one beside the one that runs
            if (!pm::store::Enabled(pm::kRouteCapture)) { Log("PushMPC is off now (Enable = 0): the capture ends"); break; }
            Log("a setting changed: the engine opens again now");
            ++changes; again(0);
        }
        if (!step()) { rc = 6; break; }
        if (set && screen) {
            live.box.Look(set->Last());   // the status text's rows change nothing else
            (void)draws.Changed(); const pm::vision::Wish eyes = pm::vision::Asked(draws.Last()); std::string no; const bool seen = screen->See(eyes, no);
            if (!no.empty()) Log("Colour vision assist cannot be drawn: %s", no.c_str());
            live.Lacks({ pm::settings::kTable[pm::settings::kRow_colourVision].key, seen ? "" : "failed" });
        }

        // ---- new frames
        // Only the wait for the very first frame may block (50 ms per call). The wait used to be decided once before this
        // loop, so the whole first drain waited 50 ms per call: a player drawing more often than every 50 ms (24 fps: every
        // 42 ms) always had a new picture by then, the loop never ended, nothing was shown and --frames was never reached
        // (CI linux-x11 hung right after the engine line in every run). Now the wait is decided per call, and taking frames
        // also stops after one refresh: a source that outruns the engine (not measured; llvmpipe could) still gets shown.
        // The X11 source keeps only the newest picture, so a picture left for the next refresh is not a backlog.
        SourceFrame f;
        const double drainUntil = Now() + 1.0 / hz;
        for (;;) {
            if (tl.Valid() && Now() >= drainUntil) { ++drainCuts; break; }
            if (!src->Next(f, tl.Valid() && eng ? 0 : 50)) break;
            const int w = f.width & ~1, h = f.height & ~1;
            const int fbits = IsHdr10(f.fmt) ? 10 : 8;
            const bool fpq = IsHdr10(f.fmt);
            if (w < 16 || h < 16) { f.Release(); continue; }
            if (Ask now{ w, h, fbits, fpq }; !now.Takes(over.Asked())) {
                if (eng) Log("the picture is now %dx%d", w, h);
                haveFp = false; now = askFor(w, h, fbits, fpq); over.Picture(now, Now()); askedAt = Now(); shownThen = shown;
                if (!step()) { f.Release(); rc = 6; g_stop = true; break; }
            }
            f.width = w; f.height = h;
            ++inFrames;
            if (f.ptr) {
                // a player that draws the same picture again (a paused video, an OSD-free redraw): no new frame
                const uint64_t fp = Fingerprint(f.ptr, f.pitch, w, h);
                if (haveFp && fp == lastFp) {
                    ++dupFrames; Engines* const next = over.Next();
                    if (!next || !next->Frames().empty() || !next->ask.Takes(over.Asked())) f.Release();
                    else if (!feed(*next, tl.Newest(), true, f)) { Log("%s", err.c_str()); rc = 7; g_stop = true; break; }   // a paused film's one picture: an engine that waits for its first takes it
                    continue;
                }
                lastFp = fp; haveFp = true;
                bool due = false;
                const int pr = prot.Feed(f.ptr, f.pitch, w, h, f.time, due);
                if (pr == 1 && pres) { pres->SetVisible(false); hidden = true; say(); }
                if (pr == -1 && pres) { pres->SetVisible(true); hidden = false; say(); }
                if (due) Log("%s", kProtectedMessage);
            }
            if (newPics++ == 0) firstNew = Now();
            lastNew = Now();
            bool disc = false;
            const uint64_t idx = tl.Add(f.time, disc, Now());   // its time, and when it got here (the delay covers both)
            if (disc) keeping.Restarted(Now());
            keeping.Rate(tl.Fps());
            // to the engine that runs and to the next one, each if it takes this size; the source has the picture back when both have read it
            struct Lent { std::function<void()> back; ~Lent() { if (back) back(); } };
            auto lent = std::make_shared<Lent>(); lent->back = std::move(f.release);
            for (Engines* const e : { &eng, over.Next() }) if (e && *e && e->ask.Takes(over.Asked()) && !g_stop) {
                f.release = [lent] {};
                if (!feed(*e, idx, disc, f)) { Log("%s", err.c_str()); rc = 7; g_stop = true; }
            }
            f.release = nullptr;
            if (g_stop) break;
        }
        for (Engines* const e : { &eng, over.Next() }) if (e && e->gpu) e->gpu->Poll();
        if (g_stop) break;
        if (tl.Valid() && over.Next() && over.TakesOver(eng ? tl.Position(Now()) : 0)) ran();
        if (!tl.Valid() || !eng) continue;

        if (!hidden && tl.Newest() >= uint64_t(tl.window) && std::fabs(tl.Fps() - told) > kAnotherRate * tl.Fps()) { told = std::round(tl.Fps() * 100) / 100; eng.Rate(told); say(); fit(); }

        // ---- one screen refresh
        if (hidden || (pres && !screen) || eng.blind) {   // blind: captured pictures nobody can read, the last one stays on the screen
            if (screen) screen->Rest();   // or the engine from before would never be done with
            std::this_thread::sleep_for(std::chrono::milliseconds(int(1000 / hz))); continue; }
        if (keeping.Same(Choose(tl.Position(Now()), keeping.Smoother(eng.smoother), eng.Frames(), eng.Discs()))) { std::this_thread::sleep_for(std::chrono::microseconds(int64_t(1e6 / hz))); continue; }   // a late film: its picture stays for more than one refresh
        const double asked = Now();
        if (screen) {
            const int b = screen->Begin(err);
            if (b < 0) { Log("%s", err.c_str()); rc = 5; break; }
            if (b == 1) { int w = 0, h = 0; pres->Size(w, h); if (!screen->Resize(w, h, err)) { Log("the screen: %s", err.c_str()); rc = 5; break; } continue; }
        } else {
            // no window: pace at the display rate ourselves
            nextTick += 1.0 / hz;
            const double sleep = nextTick - Now();
            if (sleep > 0) std::this_thread::sleep_for(std::chrono::microseconds(int64_t(sleep * 1e6)));
            else if (sleep < -0.25) nextTick = Now();
        }
        const double pos = tl.Position(Now());
        const std::vector<uint64_t> frames = eng.Frames();
        if (frames.empty()) continue;
        Pick p = Choose(pos, keeping.Smoother(eng.smoother), frames, eng.Discs());
        const double begun = Now();
        if (!p.valid) { p.valid = true; p.a = p.b = pos < double(frames.front()) ? frames.front() : frames.back(); p.t = 0; }
        if (screen) screen->Lay(live.box.Get(unsigned(screen->Width()), unsigned(screen->Height()), screen->Hdr() ? pm::OsdInk::Pq : pm::OsdInk::Srgb));
        if (eng.gpu) {
            if (!eng.gpu->Show(p, screen.get(), screen ? nullptr : &outPic, err)) { Log("GPU engine: %s", err.c_str()); rc = 7; break; }
            if (!screen) dump.Write(outPic);
        } else {
            const I420* pic = eng.host->Get(p, err);
            if (!pic) { Log("engine: %s", err.c_str()); rc = 7; break; }
            if (screen && !screen->ShowHost(*pic, err)) { Log("the screen: %s", err.c_str()); rc = 5; break; }
            if (!screen) dump.Write(*pic);
        }
        const double made = Now();
        if (screen) {
            const int r = screen->Present(err);
            if (r < 0) { Log("%s", err.c_str()); rc = 5; break; }
            if (r == 1) { int w = 0, h = 0; pres->Size(w, h); if (!screen->Resize(w, h, err)) { Log("the screen: %s", err.c_str()); rc = 5; break; } }
            ++presented;
            live.box.Fed(pm::Mono100ns(), 1000.0 / hz, p.generated());
        }
        ++shown;
        keeping.Shown(p, pos, asked, Now(), made - begun);
        if (keeping.Smoother(eng.smoother) != phases) say();
        live.Lacks(eng.Lack()); if (eng.gpu) live.Lacks(eng.gpu->LargerLack());
        pm_pacing_note(&pacing, { .handoff = int64_t(Now() * 1e7) });

        // ---- lip sync: the picture runs Delay() + about one refresh behind the player's own
        const double now = Now();
        if (!o.audioConf.empty() && now - start > 2.0 && now >= audioAt) {
            const int ms = o.audioDelayMs >= 0 ? o.audioDelayMs : int(std::lround((tl.Delay() + 1.0 / hz) * 1000));
            if (audioMs < 0 || std::abs(ms - audioMs) > 15) {
                std::string w;
                if (SetAudioDelay(o.audioConf, ms, w)) { Log("lip sync: audio-delay +%d ms in %s (the player takes it at its next start)", ms, o.audioConf.c_str()); audioMs = ms; }
                else Log("lip sync: %s", w.c_str());
            }
            audioAt = now + 10;
        }
        if (now - lastStats >= 5.0 && (g_verbose || shown - lastPrint > 0)) {
            const double dt = now - lastStats;
            Log("source %.2f fps (%llu captured, %llu repeats; taking frames ran past a refresh %llu times), shown %.1f fps, %llu generated, delay %.0f ms%s%s",
                tl.Fps(), static_cast<unsigned long long>(inFrames), static_cast<unsigned long long>(dupFrames),
                static_cast<unsigned long long>(drainCuts), double(shown - lastPrint) / dt,
                static_cast<unsigned long long>(eng.Generated()), tl.Delay() * 1000, eng.gpu ? "; " : "", eng.gpu ? eng.gpu->Stats().c_str() : "");
            lastStats = now; lastPrint = shown;
        }
        if ((o.frames > 0 && long(shown) >= o.frames) || (o.seconds > 0 && now - start >= o.seconds)) break;
    }
    live.Stop();
    if (pres) pres->SetVisible(false);   // the player's own picture, whatever still has to end here
    if (!o.audioConf.empty() && audioMs >= 0) ClearAudioDelay(o.audioConf);
    Log("done: %llu frames shown (%llu presented), %llu generated; source: %llu new pictures in %.1f s (%.2f a second)",
        static_cast<unsigned long long>(shown), static_cast<unsigned long long>(presented), static_cast<unsigned long long>(eng.Generated()),
        static_cast<unsigned long long>(newPics), lastNew - firstNew, newPics > 1 && lastNew > firstNew ? double(newPics - 1) / (lastNew - firstNew) : 0.0);
    Log("%s", pm::PacingText(pacing).c_str());
    constexpr std::chrono::milliseconds kSoon{ 100 }, kLast{ int(pm::step::kGoneMs) };
    // the order matters: frames lent by the source go back before it closes; the swapchain before its surface; the
    // surface before the instance; the window last
    if (!over.End(kSoon, [&] { if (screen) screen->Rest(); })) {
        Log("an engine is still opening or closing: capture mode ends when it is done, in %d s at the latest", int(kLast.count() / 1000));
        if (!over.End(kLast - kSoon)) { Log("it did not answer: capture mode ends without it"); std::fflush(nullptr); _exit(rc); }   // it sits in its driver, which the system clears up
    }
    screen.reset();
    if (surface && vk->inst) vkDestroySurfaceKHR(vk->inst, surface, nullptr);
    vk.reset();
    src.reset();
    pres.reset();
    return rc;
}

} // namespace
} // namespace pmc

// what every module with these engines gives the runner (routes/vapoursynth/src/engine_trial.cpp, part of this program)
extern "C" int pushmpc_engine_trial(int runs, const char* given, const char* pc, pushmpc_trial_say_fn say);

int main(int argc, char** argv)
{
    pmc::Options o;
    std::string why;
    if (!pmc::ParseOptions(argc, argv, o, why)) { std::fprintf(stderr, "pushmpc-capture: %s\n%s", why.c_str(), pmc::kUsage); return 2; }
    if (o.help) { std::fputs(pmc::kUsage, stdout); return 0; }
    if (!o.audioOff.empty()) return pmc::ClearAudioDelay(o.audioOff) ? 0 : 1;
    if (o.trial) _exit(PUSHMPC_TRIAL_EXIT + pushmpc_engine_trial(o.trial, o.trialGiven.c_str(), o.trialPc.c_str(), [](const char* word, const char* text) { std::printf("%s %s\n", word, text); std::fflush(stdout); }));   // a driver's threads may not end with the engine
    pmc::g_verbose = o.verbose;
    if (!o.log.empty()) pmc::g_log = std::fopen(o.log.c_str(), "a");
#if defined(__APPLE__)
    // AppKit wants the main thread: the run goes to a worker (no window: it can stay here)
    if (o.present && !o.list && !o.selftest) return pmc::MacMain([&] { return pmc::Run(o); });
#endif
    return pmc::Run(o);
}
