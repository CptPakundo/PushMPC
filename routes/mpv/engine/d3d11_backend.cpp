// D3D11Backend: pushcore on the decoder's own D3D11 device, zero copy in.
//   in:  the decoder texture (array slice) -> pushcore (it copies it into its ingress ring on the GPU)
//   out: pushcore's output texture -> one GPU draw / copy into the filter's texture (BGRA, X2BGR10 or RGBAF16, the
//        formats FFmpeg's D3D11 frames and mpv's d3d11 interop both know; pushcore's SDR RGBA8 lands in BGRA through
//        the view formats) -> pushcore_presented at once. mpv may hold many frames; pushcore's ring never waits on it.
//        The draw has its own pipeline state (a deferred context's command list, run with mpv's state restored): mpv's
//        renderer shares the immediate context and leaves its scissor rectangle bound (Draw).
// Settings: PushMPC's Auto (routes/dshow/src/PushMpcAuto.h through routes/vapoursynth/src/autopick.h, as the VapourSynth route), the
// HKCU\Software\PushMPC values, then the filter's options. One pushcore per process stays warm across instances
// (mpv rebuilds the filter on every seek): same device + stream + settings -> flush, settings only -> setSettings +
// reload, else reopen.
#include "../../../base/env.h"   // the one environment reader
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <tuple>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "autopick.h"
#include "../../../logic/auto/step/film.h"    // a late film: what gives way, when it comes back
#include "../../../logic/auto/step/count.h"   // Since, PlanCount, GiveWay
#include "../../../logic/auto/step/types.h"   // State
#include "PushMpcRouteCost.h"   // the route's measured work, read as the MPC-HC filter reads it
#include "engine.h"
#include "../../../platform/os/status_file.h"
#include "../../../platform/core/player_core.h"   // the one way a player module takes the core
#include "../../../platform/core/core_film.h"     // what the running pictures cost, to and from the one store
#include "../../../platform/core/graph_open.h"   // how a graph opens, and one beside the running one that takes over
#include "pushmpc/pushcore_outinfo.h"   // the hosts' one re-read of the output info by generation
#include "../../../logic/hdr/side_trace.h"    // pm::OutputSideRule: what the output frames keep of the source's HDR side data
#include "pushmpc/pm_data_root.h"   // registry root and the data root from the names table
#include "d3d11_content.h"
#include "core_out_map.h"
#include "assumed_gpu.h"   // what Auto assumes of the adapter when pushcore_capabilities does not answer
#include "../../../platform/display/vrr_switch.h"   // variable refresh for the player alone
#include "../../../platform/display/hdr_host.h"   // the player's screens: the HDR calibration pin and HDR10+ Gaming
#include "../../../platform/gpu/adapter.h"   // the adapter behind mpv's device and its family

using Microsoft::WRL::ComPtr;

namespace pme {
namespace {

bool DirExists(const std::wstring& d) { const DWORD a = GetFileAttributesW(d.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
// pushcore's own log on this route (as the filter's and the VapourSynth route's): <data root>\logs\pushcore-engine-mpv.log
// (pm::DataRoot: tests point PUSHMPC_DATA_DIR at a scratch root)
std::wstring CoreLogPath()
{
    std::wstring d = pm::DataRoot();
    if (d.empty()) return {};
    CreateDirectoryW(d.c_str(), nullptr);
    d += L"\\logs"; CreateDirectoryW(d.c_str(), nullptr);
    return d + L"\\pushcore-engine-mpv.log";
}
bool IsHdr(int32_t t) { return t == 16 || t == 18; }

void SayCosts(const std::string& t) { Log("d3d11: " + t); }

// ------------------------------------------------------------------------------------------------ the warm core
struct Warm {
    std::mutex lock;
    pm::Core loaded; const PushCoreApi* api = nullptr;   // the table inside loaded, once it is loaded
    std::wstring dllPath;
    PushCore* core = nullptr;
    ID3D11Device* device = nullptr;        // weak: identity only (the core holds its own reference)
    std::vector<uint8_t> key;              // stream info + settings bytes
    std::vector<uint8_t> settings;
    PushCoreOutputInfo out = pmSized<PushCoreOutputInfo>();
    bool owned = false;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t, int32_t, int32_t>, std::pair<std::array<int32_t, 4>, std::array<float, 3>>> colours;   // last seen per stream: colour, HDR10 static metadata
    // fast start (as the MPC-HC filter): on a cold open "core" is first a quick graph (NVIDIA Image Scaling for RTX VSR,
    // no NGX: ~0.5 s); the full graph opens beside it (pushcore's GPU-only warm-up: no use of mpv's immediate
    // context, so no decoder lock) and takes over at a submit (Handover)
    pm::ChangeOver over;
    bool Quick() const { return over.Expects(pm::ChangeOver::Kind::FastStart); }   // core is the quick graph and the full one is on its way
    PushCore* retired = nullptr;     // the old graph after its last frame: closed at the next seek or close
    bool fullOpened = false;         // a full graph opened in this process (its NGX core may still be warm: no quick start)
    // a quick graph opens with PUSHCORE_FLAG_QUICK_GRAPH (the held-frame route never arms there) and the full graph takes its gate at the handover;
    // the gate goes on across a reopen for the same file (the content re-decide reopens the quick graph: the old one is closed before the new one
    // opens) and starts from zero with a new one. A core without these calls: their pointers are null. file = the player's file number of the
    // last Acquire (the file option: the mpv scripts' side file, player_file.h; "" = not given)
    std::string file; bool fileSeen = false;
    ULONGLONG quickTick = 0;
    // W4g: Neural Rendering Auto's cut hold (pm::NrCutHost) across backend instances of the same file: a new instance in the
    // same file with the same settings and display keeps it; a new or unknown file number, other settings or another display
    // start it again (an input change)
    pm::NrCutHost nrCut;
    std::string nrFile; pm::Settings nrSettings; pm::Display nrDisp; bool nrSeen = false;
    pm::step::GrainUnmeasured grainNone;
    pm::step::LostUpscalers lostSr;   // the upscalers this file lost, across its backend instances (mpv makes a new one at every seek)
    pm::step::LateFilm late;          // what this file gave up because it was late, across them too: a new instance in the same file is a seek
    // round 10 ("Count the cost"): the held-frame route's measured work as Auto counts it (pm::RouteWatch, as the filter),
    // read from the running full graph once a second at a submit; kept here with the core's gate (it survives mpv's
    // filter rebuild at every seek and the warm reload), from zero with a new file number as the gate is
    pm::SourcePace pace;   // this file's cadences, kept over mpv's filter rebuild at every seek as the watch below is
    pm::RouteWatch route;
    ULONGLONG routeTick = 0;
    pm::CoreFilm film{ pm::measure::kSecond };   // what the running graph's pictures cost, for the film they are of: mpv makes a new instance at every seek
};
Warm& W() { static Warm* w = new Warm(); return *w; }   // never destroyed: the core may outlive every instance
// a core closed on its own thread (a close waits for any graph build in the process; mpv's threads never do)
void CloseAsync(const PushCoreApi* api, PushCore* core, const char* what)
{
    if (!api || !core) return;
    std::thread([api, core, what] { const ULONGLONG t0 = GetTickCount64(); api->close(core); Log(std::format("d3d11: {} closed in {} ms (own thread)", what, GetTickCount64() - t0)); }).detach();
}
void CloseRetired(Warm& w) { CloseAsync(w.api, std::exchange(w.retired, nullptr), "the old graph"); }
// what runs or opens beside the core goes (a reopen, another stream); a graph that still opens is closed by its own thread
void DropOver(Warm& w)
{
    w.over.GiveUp([&](PushCore* c) { CloseAsync(w.api, c, "the full graph (not taken over)"); });
    CloseAsync(w.api, w.over.TakeOld(), "the old graph");
    CloseRetired(w);
    w.over.ForgetDrop();
}
std::vector<uint8_t> BytesOf(const PushCoreSettings& ps) { const auto* p = reinterpret_cast<const uint8_t*>(&ps); return { p, p + sizeof(ps) }; }

// The runtime root, as the filter and the VapourSynth route pass it to pushcore_capabilities and pushcore_open (the
// VFG / VSR / FidelityFX files live there, not in the core folder)
std::wstring RuntimeRoot(const Options& o, const std::wstring& coreDir)
{
    std::wstring r = pm::stored::Wide(Opt(o, "runtime_dir"));
    if (r.empty()) r = pm::InstalledPart(L"runtime", L"RuntimeRoot");
    return DirExists(r) ? r : coreDir;
}

bool LoadCore(const Options& o, std::wstring& coreDir, std::string& why)
{
    Warm& w = W();
    coreDir = pm::stored::Wide(Opt(o, "core_dir"));
    if (coreDir.empty()) coreDir = pm::InstalledPart(L"core", L"CoreFolder");
    if (w.api) return true;
    w.dllPath = pm::CoreFile(coreDir);
    w.loaded = pm::LoadPlayerCore(w.dllPath, RuntimeRoot(o, coreDir));
    if (!w.loaded) { why = w.loaded.why; return false; }
    w.api = &w.loaded.api;
    return true;
}

// pushcore calls that may raise (an NVIDIA stack failure): SEH, in a function without C++ unwinding
int SehCaps(const PushCoreApi* a, uint64_t luid, const wchar_t* root, PushCoreCaps* c)
{
    __try { return a->capabilities(luid, root, c); } __except (EXCEPTION_EXECUTE_HANDLER) { return PUSHCORE_ERROR; }
}

// ------------------------------------------------------------------------------------------------ the copy pass
const char kShader[] = R"(
Texture2D<float4> src : register(t0);
float4 vs(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }
float4 ps(float4 pos : SV_Position) : SV_Target { return src.Load(int3(pos.xy, 0)); }
)";

uint32_t PmFmtOfDxgi(uint32_t f)
{
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM: return PMENG_FMT_BGRA;
    case DXGI_FORMAT_R10G10B10A2_UNORM: return PMENG_FMT_X2BGR10;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return PMENG_FMT_RGBAF16;
    default: return PMENG_FMT_NONE;
    }
}

class D3D11Backend : public Backend {
public:
    ~D3D11Backend() override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        if (!m_owns) return;
        if (const std::string costs = w.core ? pm::CoreAccount::Text(*w.api, w.core) : std::string(); !costs.empty()) Log("d3d11: " + costs);
        w.film.Close(SayCosts);
        // the fast start goes on for the next instance, a change of this one's does not
        if (w.over.Expects(pm::ChangeOver::Kind::Change)) w.over.GiveUp([&](PushCore* c) { CloseAsync(w.api, c, "the new graph (the filter went before it took over)"); });
        Lock();
        ReturnAll();
        EndOld(w, "the filter goes");
        Unlock();
        CloseRetired(w);
        w.owned = false;   // the core stays warm for the next instance
    }

    bool Init(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
    {
        if (!dev.d3d11_device) { why = "no D3D11 device"; return false; }
        if (st.fmt != PMENG_FMT_NV12 && st.fmt != PMENG_FMT_P010) { why = "pushcore takes NV12 / P010 textures"; return false; }
        m_dev = static_cast<ID3D11Device*>(dev.d3d11_device);
        m_dev->GetImmediateContext(&m_ctx);
        m_ctx.As(&m_ctx4);
        m_lock = dev.lock; m_unlock = dev.unlock; m_lockCtx = dev.lock_ctx;
        m_st = st;

        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        if (w.owned) { why = "pushcore is in use by another instance in this process"; return false; }
        std::wstring coreDir;
        if (!LoadCore(o, coreDir, why)) return false;
        m_screens = pm::hdr::ScreenHost::Open(Log, true);
        pm::VrrAtPlayerStart(Log);

        // settings: registry, then the options (same words as the VapourSynth route's arguments)
        m_options = o;
        std::string overrides;
        const pm::Settings s = Stored(&overrides);
        m_watch.Start(s);

        // colour: the frame's when known (first frame), else the last instance of this stream, else a guess
        const bool ten = st.fmt == PMENG_FMT_P010;
        auto ck = std::make_tuple(st.width, st.height, st.fmt, st.fps_num, st.fps_den);
        std::array<int32_t, 4> col = { st.range, st.matrix, st.primaries, st.transfer };
        std::array<float, 3> meta = { st.mastering_peak_nits, st.max_cll_nits, st.max_fall_nits };
        if (auto it = w.colours.find(ck); it != w.colours.end()) { col = it->second.first; meta = it->second.second; }
        else {
            if (col[1] == 2 || col[1] == 0) col[1] = ten && (st.width >= 3200 || st.height >= 1800) ? 9 : st.width < 1024 && st.height < 600 ? 6 : 1;
            if (col[3] == 2 || col[3] == 0) col[3] = col[1] == 9 && ten ? 16 : 1;
            if (col[2] == 2 || col[2] == 0) col[2] = col[1] == 9 ? 9 : 1;
            if (col[0] == 0) col[0] = 1;
        }
        m_col = col;
        m_st.mastering_peak_nits = meta[0]; m_st.max_cll_nits = meta[1]; m_st.max_fall_nits = meta[2];

        // the GPU and the display as Auto sees them
        // R-MN1: the query once ran with structSize 0 and the core folder as the root, so it always failed and Auto
        // fell to x1 with frame generation off. Now: the right struct, the runtime root, mpv's own adapter.
        pm::GpuAdapter ad;   // mpv's own adapter (the decoder's): the one Auto must judge, not DXGI's first
        pm::AdapterOfDevice(m_dev.Get(), ad);   // none: ad's defaults (other GPU, LUID 0)
        const uint64_t luid = ad.luid;
        const std::wstring runtimeRoot = RuntimeRoot(o, coreDir);
        auto caps = pmSized<PushCoreCaps>();
        int cr = SehCaps(w.api, luid, runtimeRoot.c_str(), &caps);
        if (cr != PUSHCORE_OK && luid) {   // an adapter pushcore does not list (a software device): its first one
            caps = pmSized<PushCoreCaps>();
            cr = SehCaps(w.api, 0, runtimeRoot.c_str(), &caps);
        }
        m_assumedCaps = false;
        pm::Gpu g = pm::GpuOf(cr == PUSHCORE_OK ? &caps : nullptr, pm::kRoutes[pm::kRoutePcMpv].stages, [](const char* t) { return pm::stored::Wide(t); });
        if (cr == PUSHCORE_OK) {
            Log(std::format("d3d11: capabilities: {} ({}, vendor {:04X} device {:04X}), available 0x{:X}", caps.adapter,
                pm::stored::Bytes(pm::FamilyName(g.family)), caps.vendorId, caps.deviceId, g.available));
        } else {
            // no answer: judge mpv's adapter by its name and vendor, assume what that class runs with Setup's files
            g.name = ad.name;
            const AssumedGpu a = AssumeGpu(ad.family);
            g.family = a.family; g.hardware = g.available = a.caps;
            for (uint32_t i = 0; i < pm::kCapCount; ++i) if (!g.has(i)) g.reason[i] = L"capabilities unknown (pushcore did not answer)";
            m_assumedCaps = true;
            Log(std::format("d3d11: capabilities: the core gave no answer ({}); judged by the adapter: {} ({}, vendor {:04X}), assumed 0x{:X}",
                caps.reason[0][0] ? caps.reason[0] : "no reason given", pm::stored::Bytes(g.name),
                pm::stored::Bytes(pm::FamilyName(g.family)), ad.vendor, g.available));
        }
        const pm::learned::Who who{ pm::learned::CardOf(g.name), pm::DriverText(ad.driver) };
        m_src.w = st.width; m_src.h = st.height;
        m_src.fps = st.fps_num > 0 && st.fps_den > 0 ? double(st.fps_num) / st.fps_den : 23.976;
        m_src.hdr = IsHdr(col[3]); m_src.tenBit = ten; m_src.bppEq = -1;
        pm::TellRoute(s, pm::kRoutePcMpv, Log);
        const HWND wnd = pmvs::MpvWindow();
        pm::hdr::ScreenLight(wnd, m_screens.get(), m_light);
        m_file = Opt(o, "file");   // round 8b: the player's file number (a new one: the route's gate starts from zero)
        // round 10: the route's counted cost of this file (a new file number: from zero, as Acquire resets the gate)
        if (!m_file.empty() && w.fileSeen && m_file != w.file) w.route.Reset();
        m_src.route = w.route.Term(); m_routeSeen.Take(w.route);
        m_disp = ScreenOf(pm::QueryDisplay(wnd, s.vrr, g.nvidia()), wnd, s.vrr);
        // W4g: the NR cut hold of this file (Warm: a new instance in the same file keeps a switch-off made at a cut)
        if (m_file.empty() || !w.nrSeen || m_file != w.nrFile) w.pace.Reset(); else w.pace.steps.Reset();   // the same file: a seek
        if (m_file.empty() || !w.nrSeen || m_file != w.nrFile || !(s == w.nrSettings) || !(m_disp == w.nrDisp)) w.nrCut.NewFile();
        if (m_file.empty() || m_file != w.nrFile) w.lostSr = {};
        const bool another = w.film.Open(pm::CoreFilm::Stored(pm::Costs(pm::FirstCostsOf(g.name, g.family)), who, SayCosts), who,   // what every plan here counts with; no file number: the same stream again
                                         m_file.empty() ? std::format("{}x{} {}/{}", st.width, st.height, st.fps_num, st.fps_den) : m_file, SayCosts);
        if (another || !(s == w.nrSettings)) w.late = pm::step::LateFilm(pm::policy::OrderOf(s.preset)); else w.late.Break(pm::MonoS());   // the same film: a seek
        w.late.Shown(m_disp.refreshHz, m_src.fps, m_disp.vrr);
        w.lostSr.Strike(g);
        pm::live::Held::One().box.Cost([to = w.film.account.notes](double ms) { to->Work(pm::measure::element::StatusText, ms); });   // what the status text's paintings take
        w.nrFile = m_file; w.nrSettings = s; w.nrDisp = m_disp; w.nrSeen = true;
        m_src.nrCut = w.nrCut.hold.state;
        m_settings = s; m_gpu = g;
        m_choice = DecideNow({ .open = true }); m_filmBreaks = w.late.Breaks(); w.pace.Take();   // pushcore tone-maps for an SDR display (displayHdr 0)
        m_limited = col[0] != 2;
        // tests: a fixed multiplier whatever Auto says
        m_forceK = std::clamp(std::atoi(Opt(o, "force_multiplier", "0").c_str()), 0, m_gpu.core.Max());
        m_ps = Ask(s, m_choice);
        // tests: every written output compared with pushcore's frame it came from (Verify; a CPU readback per frame)
        { wchar_t v[4] = {}; m_verify = pm_env_w(L"PUSHMPC_ENGINE_VERIFY", v, 4) && v[0] == L'1' && !v[1]; }
        Log(std::format("d3d11: {}x{} {}, colour {}/{}/{}/{}; display {:.3f} Hz HDR {}; GPU {} ({}); Auto x{} SR {} -> {}x{}{}{}; Neural Rendering: {}",
            st.width, st.height, ten ? "P010" : "NV12", col[0], col[1], col[2], col[3], m_disp.refreshHz, m_disp.hdr ? "on" : "off", pm::stored::Bytes(g.name),
            pm::stored::Bytes(pm::FamilyName(g.family)), m_choice.multiplier, m_choice.sr ? "on" : "off", m_choice.outW, m_choice.outH,
            overrides.empty() ? "" : "; overridden:", overrides, pm::stored::Bytes(m_choice.cleanNote)));   // W4a: the NR note (incl. an older core's default look)

        m_runtimeRoot = runtimeRoot;
        if (!Acquire(coreDir, why)) {
            if (!m_assumedCaps || m_forceK || m_ps.multiplier <= 1) return false;
            // the assumed capabilities were wrong (files missing): play without frame generation rather than not at all
            Log("d3d11: open with the assumed frame generation failed (" + why + "): retrying without it");
            pm::ChoiceMultOf(m_choice, 1, 0);
            m_ps = Ask(s, m_choice);
            why.clear();
            if (!Acquire(coreDir, why)) return false;
        }
        w.owned = true;
        m_owns = true;
        Fill(out);
        Tell();
        return true;
    }

    // ContentDetect's class (measured on the frames, content_tap.h): Auto decides again with it at the next submit
    void OnContent(int cls, bool cg, float conf) override { m_cdCls = cls; m_cdCg = cg; m_cdConf = conf; m_cdPending = true; }

    pm::Settings Stored(std::string* overrides = nullptr) const
    {
        pm::Settings s = pm::LoadSettings();
        const std::wstring over = pmvs::ApplyOptions(s, [&](std::wstring k) {   // the hosts' one option list; mpv lower-cases option keys
            for (wchar_t& c : k) c = wchar_t(towlower(c));
            return pm::stored::Wide(Opt(m_options, pm::stored::Bytes(k).c_str()));
        });
        if (overrides) *overrides = pm::stored::Bytes(over);
        return s;
    }
    // a setting of the user's or his screen changed while the file plays: Auto decides again at once, beside the running graph. Another output size
    // or signal (mpv's own chain is made for the ones it has) and PushMPC switched off need a new open: for a setting the player makes it now (pmeng_output.reopen)
    bool Again(pm::OsdWhy what)
    {
        const pm::Choice c = DecideNow({ .user = what == pm::OsdWhy::Setting, .screen = what == pm::OsdWhy::Display });
        const bool now = m_settings.enable && c.outW == m_choice.outW && c.outH == m_choice.outH && c.hdr == m_choice.hdr;
        Log(std::format("d3d11: {} changed while the file plays: {}", what == pm::OsdWhy::Display ? "the screen" : "a setting", now ? "Auto decides again" : what == pm::OsdWhy::Setting ? "another output size or signal (or PushMPC off): the filter is opened again now" : "another output size: from the next seek or file on"));
        if (!now) m_reopen |= pm::WayOf({ .user = what == pm::OsdWhy::Setting, .shape = false }) == pm::Way::Reopen;
        if (now) m_userSet = what, W().nrSettings = m_settings, W().nrDisp = m_disp, W().nrCut.NewFile();
        if (now && what == pm::OsdWhy::Setting) W().late = pm::step::LateFilm(pm::policy::OrderOf(m_settings.preset));   // the user's own change: everything given up starts over
        if (now) W().late.Shown(m_disp.refreshHz, m_src.fps, m_disp.vrr);
        return now;
    }
    // After each source picture: does the film keep up (step/film.h)? The work is what pushcore measures for a full group; the count is Auto's own; a picture step
    // is one whose plan, made under it, costs less at the count that runs. What is given up or comes back is one more reason to decide again (Submit)
    void LateLook(Warm& w)
    {
        if (w.over.Busy()) return;
        const double now = pm::MonoS();
        w.late.Work(m_groupMs, 1000.0 / std::max(1.0, m_src.fps));
        bool done = false; const auto caughtUp = [&] { if (!std::exchange(done, true)) w.film.CatchUp(SayCosts); };   // the film is late: only then is a plan asked for
        const auto gives = pm::step::GiveWay(w.late, now, m_choice, m_settings.smoother == pm::kAuto && !m_forceK, [&](int most, int code, bool beside) { caughtUp(); return Under(most, code, { .open = !beside }, beside); });
        if (const char* why = w.late.Kept()) Log(std::string("d3d11: the film is late, ") + why);
        if (gives == pm::step::LateFilm::Gives::Pictures) Log(std::format("d3d11: {}: at most {} pictures a frame from here", w.late.Counts(), w.late.Cap()));
        if (gives == pm::step::LateFilm::Gives::Step) Log(std::format("d3d11: {}: {} gives way", w.late.Counts(), w.late.Step()));
        else if (const std::string_view back = w.late.StepBack(now); !back.empty()) Log(std::format("d3d11: {} comes back: there is room for it, or the film was at a break", back));
    }
    void UserSet()
    {
        const bool news = m_watch.Look([this] { return Stored(); });
        pm::live::Held::One().box.Look(m_watch.Last());   // the status text's rows change nothing else
        if (!news) return;
        const pm::Settings was = std::exchange(m_settings, m_watch.Last());
        if (m_settings.vrr != was.vrr) ReadScreen();
        if (!Again(pm::OsdWhy::Setting)) m_settings = was;
    }
    // the player's screen as Auto sees it: Windows' and the driver's facts under what the player said of it
    pm::Display ScreenOf(const pm::Display& d, HWND wnd, pm::VrrMode vrr) const
    {
        const auto said = [this](const char* k) { const std::string v = Opt(m_options, k); return v.empty() ? -1 : std::atoi(v.c_str()); };
        return pmvs::ResolveDisplay(d, wnd != nullptr, vrr, OptNumber(m_options, "display_fps"), said("display_hdr"), said("display_fs"));
    }
    // the player says that its screen changed (another rate, full screen on or off): read again on the reader's own thread (the driver can take seconds)
    int Set(const Options& o) override
    {
        std::lock_guard<std::mutex> lk(W().lock);
        for (const auto& [k, v] : o) m_options[k] = v;
        ReadScreen();
        return 1;
    }
    void ReadScreen()
    {
        if (!m_screen) m_screen.emplace([](std::function<void()> f) { std::thread(std::move(f)).detach(); });   // this module is never unloaded
        m_screen->Start({ pmvs::MpvWindow(), m_settings.vrr, m_gpu.nvidia() });
        m_screenSeen = 0;
    }
    void ScreenSet()   // SDR or HDR stays: mpv's chain is made for it
    {
        const uint32_t n = m_screen ? m_screen->Changes() : 0;
        if (n == m_screenSeen) return;
        m_screenSeen = n;
        const auto a = m_screen->Latest();
        pm::Display d = ScreenOf(a->d, a->wnd, m_settings.vrr);
        d.hdr = m_disp.hdr; d.hdrRead = m_disp.hdrRead;
        if (d == m_disp) return;
        const pm::Display was = std::exchange(m_disp, d);
        if (!Again(pm::OsdWhy::Display)) m_disp = was;
    }

    int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        if (src.mem != PMENG_MEM_D3D11 || !src.d3d11_texture) { err = "pushcore: expected a D3D11 texture"; return PMENG_ERROR; }
        w.pace.Feed(ptsUs * 10, (flags & PMENG_SUBMIT_DISCONTINUITY) != 0, m_src.fps);
        if (w.core && !w.Quick() && GetTickCount64() - w.routeTick >= kRoutePollMs) {
            // round 10 ("Count the cost"): the route's state and measured work of the running full graph (never the quick
            // graph: it never arms), once a second as the filter's Auto tick (pm::RouteWatch: counted one share window
            // after the arm, only higher while armed, gone at the gate's disarm). The warm reload below runs inside this
            // submit, so a read never sees its warm-up.
            w.routeTick = GetTickCount64();
            auto rs = pmSized<PushCoreStats>();
            const bool statsOk = w.api->stats(w.core, &rs) == PUSHCORE_OK;
            if (statsOk) { Tell(pm::OsdWhy::None, &rs); TimeFilm(rs); }
            m_groupMs = statsOk && rs.fullCostRecentN ? rs.fullCostRecentMs : -1;
            const bool valid = statsOk;
            // W4g: NR Auto's hand-drawn switch-off waits for the next scene cut: pushcore's cut guard count (frame generation
            // only; NR at 1x: none, the hold lasts until a new file or an input change), stepped with the class the running
            // choice was made with; a release asks for one re-decide at once (below)
            if (statsOk) w.nrCut.FeedCore(rs.cutGuardCuts);
            {
                const int was = w.nrCut.hold.state;
                const int now = w.nrCut.Step(m_settings.cleanUp == pm::kNrAuto && m_gpu.has(pm::kCapNr), m_settings.nrPreset, m_src.contentClass, m_src.contentCg, m_ps.nr != 0);
                if (now != was) Log(now == 2 ? std::format("d3d11: Neural Rendering Auto: scene cut ({} counted): switched off now (hand-drawn animation; until a settings change or the next file)", w.nrCut.cuts)
                                             : now == 1 ? std::format("d3d11: Neural Rendering Auto: held on until the next scene cut (hand-drawn animation measured; {} cuts counted so far)", w.nrCut.cuts)
                                             : std::format("d3d11: Neural Rendering Auto: the hold ended before a cut (the class changed, Neural Rendering stopped or Auto is off): no switch-off"));
            }
            // the upscaler stopped while the file plays: one re-decide now without it, as at the NR release
            if (const auto say = w.lostSr.Take(rs, statsOk); say != pm::step::LostUpscalers::Say::Nothing) {
                if (say == pm::step::LostUpscalers::Say::Replace) { w.lostSr.Strike(m_gpu); m_srReplace = true; }
                Log(std::string("d3d11: ") + pm::step::LostUpscalers::Line(say));
            }
            UserSet();
            ScreenSet();
            if (w.grainNone.Take(rs, statsOk)) Log("d3d11: " + std::string(w.grainNone.kWhy));
            const pm::RouteCost rc = pm::RouteCostFromStats(rs, valid);   // the filter's reader too (PushMpcRouteCost.h)
            const pm::RouteWatch::Event ev = w.route.Observe(valid, valid && rs.routeArmed != 0, rc, double(w.routeTick) / 1000.0);
            // round 15a: an arm again in this file counts the term an earlier arm measured at once (RouteWatch::Remembered)
            const bool remembered = ev == pm::RouteWatch::Event::Counted && w.route.Remembered();
            const pm::RouteCost shown = remembered ? w.route.Term() : rc;
            if (ev == pm::RouteWatch::Event::Counted) Log(std::format("d3d11: the held-frame route is armed and measured ({:.1f} ms per source frame{}: test {:.2f}, repair {:.2f} x {:.0f} %, hold compose {:.2f} x {:.0f} %{}): Auto decides again with it",
                                                                     pm::RouteMeanMs(shown), remembered ? ", the highest an earlier arm of this file measured (this arm's readings replace it when higher)" : "",
                                                                     std::max(0.0, shown.testMs), std::max(0.0, shown.repairMs), 100.0 * shown.repairShare, std::max(0.0, shown.composeMs), 100.0 * shown.composeShare, shown.lineInCompose ? ", line art in it" : ""));
            else if (ev == pm::RouteWatch::Event::Gone) Log("d3d11: the held-frame route disarmed (no held drawings now): its cost is no longer counted; nothing applies at once");
            else if (ev == pm::RouteWatch::Event::Grew) Log(std::format("d3d11: the held-frame route's measured work grew to {:.1f} ms per source frame (test {:.2f}, repair {:.2f} x {:.0f} %, hold compose {:.2f} x {:.0f} %{}): Auto decides again with it (a lower multiplier applies at once)",
                                                                        pm::RouteMeanMs(rc), std::max(0.0, rc.testMs), std::max(0.0, rc.repairMs), 100.0 * rc.repairShare, std::max(0.0, rc.composeMs), 100.0 * rc.composeShare, rc.lineInCompose ? ", line art in it" : ""));
        }
        // the route counted or gone since this instance's last decision: Auto again now (not paced by kRedecideMs: the
        // gate's own arm / disarm is the hysteresis). The count of pictures stays (count.h): the rest of the plan gives way.
        // Round 12: the counted term grew since: Auto again now too, but only a lower frame generation quality is
        // applied (pm::RouteGrowthApplies, then the whole new choice); anything else waits for the next re-decide here (a
        // content change, the route's switch or a seek). A film that falls behind all the same is the late rule's (LateLook).
        // A fixed Smoother or a forced multiplier stays: no growth path.
        const pm::RouteSeen::Due routeKind = m_routeSeen.Check(w.route);
        const pm::step::RouteVerdicts rv = pm::step::RouteVerdictsOf(routeKind == pm::RouteSeen::Due::Switch, routeKind == pm::RouteSeen::Due::Grew, m_settings.smoother == pm::kAuto, m_forceK != 0, false);
        const bool routeDue = rv.due, routeGrew = rv.grew;
        if (rv.take) m_routeSeen.Take(w.route);
        // round 15a: the route disarmed and stayed so for one re-decide pace (kRedecideMs, this host's own): Auto again
        // without its cost (the filter's paced measured-cost path does this there); an arm again before it cancels it
        if (m_goneTick && (w.route.Counted() || w.route.Armed())) m_goneTick = 0;
        if (m_goneTick && GetTickCount64() - m_goneTick >= kRedecideMs) {
            m_goneTick = 0; m_cdPending = true;
            Log(std::format("d3d11: the held-frame route stayed disarmed for {} s: Auto decides again without its cost", kRedecideMs / 1000));
        }
        // P23: as the filter: while the quick graph plays, or a change's new graph opens, or the old graph still delivers up to the
        // handover frame, a re-decide waits. Applied then on the graph that took over (live, or one more change over), so a graph
        // is built once and never thrown away for a re-decide; the running graph keeps its own settings meanwhile.
        const bool quickPhase = w.over.Busy();
        if (w.over.Expects(pm::ChangeOver::Kind::Change) && w.over.Opening() && GetTickCount64() - w.quickTick > pm::kOpenBoundMs) {
            w.over.GiveUp([&](PushCore* c) { CloseAsync(w.api, c, "the new graph (late)"); });
            Keeps("did not open within the bound");
        }
        if (quickPhase && m_cdPending && !m_cdHeld) { m_cdHeld = true; Log(std::format("d3d11: content {} measured while another graph opens: Auto decides again after the handover", m_cdCls)); }
        const bool cdDue = !quickPhase && m_cdPending && (m_cdApplied == 0 || GetTickCount64() - m_cdApplied >= kRedecideMs);
        // round 15a: the route disarmed since this instance's last decision: the running choice stays (a disarm applies
        // nothing at once; RouteWatch keeps the term for an arm again in this file). What a frame may cost more comes with the next
        // re-decide here (a content change, the route staying disarmed for kRedecideMs above, or the route's own switch), a higher multiplier at a seek.
        // Named in the route's re-decide line (the harness reads it).
        if (routeKind == pm::RouteSeen::Due::Gone && !cdDue) {
            Log(std::format("d3d11: Auto again (held-frame route disarmed: its cost no longer counted): x{} -> x{} [stopped at: {}]; predicted {:.1f} ms of {:.1f} ms budget; the choice stays (a disarm applies nothing at once)",
                            m_ps.multiplier, m_ps.multiplier, pm::stored::Bytes(m_choice.stoppedAt), m_choice.predictedMs, m_choice.budgetMs));
            m_routeSeen.Take(w.route);
            m_goneTick = std::max<ULONGLONG>(1, GetTickCount64());
        }
        // W4g: the NR hold released at a cut: one re-decide now (not paced; never in the quick phase: it waits for the handover)
        const bool nrRelease = !quickPhase && w.nrCut.release;
        const bool srReplace = !quickPhase && (m_srReplace || m_userSet != pm::OsdWhy::None);
        const bool paceDue = !quickPhase && w.pace.Moved();   // a second cadence (24p and 30p in one file): one plan that holds one on-screen rate for both
        const bool lateDue = !quickPhase && (w.late.Cap() != m_filmMost || w.late.Code() != m_filmCode);   // a late film gave something up, or it comes back
        const bool breakDue = !quickPhase && w.late.Breaks() != m_filmBreaks;   // a seek or a pause: the count may move here
        const bool growOnly = routeGrew && !cdDue && !nrRelease && !srReplace && !paceDue && !lateDue && !breakDue;   // entered for the grown term alone: only a step-down applies
        if (!quickPhase && (routeDue || routeGrew || cdDue || nrRelease || srReplace || paceDue || lateDue || breakDue)) {
            // a measured class change: Auto again with it, at most once per kRedecideMs; a core setting that needs another graph (animation,
            // its extras, the anime upscaler) gets it beside the running one, which plays on (Handover)
            m_src.contentClass = m_cdCls; m_src.contentConf = m_cdConf; m_src.contentCg = m_cdCg;
            // the armed held-frame route's measured work as Decide's own term (round 10: counted, as the filter does)
            m_src.route = w.route.Term();
            const bool routeCounted = w.route.Counted();
            // W4g: the NR cut hold with the class this Decide sees (a measured hand-drawn class while NR runs: held on until the
            // next cut; released: off)
            m_src.nrCut = w.nrCut.Step(m_settings.cleanUp == pm::kNrAuto && m_gpu.has(pm::kCapNr), m_settings.nrPreset, m_src.contentClass, m_src.contentCg, m_ps.nr != 0);
            const bool less = lateDue && (w.late.Code() > m_filmCode || (w.late.Cap() && (!m_filmMost || w.late.Cap() < m_filmMost)));
            pm::Choice c = DecideNow({ .broke = breakDue, .user = m_userSet == pm::OsdWhy::Setting, .screen = m_userSet == pm::OsdWhy::Display, .cadence = paceDue, .drawn = cdDue });
            m_filmBreaks = w.late.Breaks();
            const pm::PlanSettings ps = Ask(m_settings, c);
            // round 12: for a grown term alone, only a lower multiplier changes anything (then the whole new choice)
            const bool paceOnly = paceDue && !routeDue && !routeGrew && !cdDue && !nrRelease && !srReplace && !lateDue && !breakDue;   // no one rate for the cadences: what runs stays
            const bool change = std::memcmp(&ps, &m_ps, sizeof(ps)) != 0 && (!paceOnly || ps.plan || m_ps.plan) && c.outW == m_choice.outW && c.outH == m_choice.outH
                                && (!growOnly || [&] {
                                    pm::Choice r = m_choice, n = c; if (m_forceK) r.multiplier = n.multiplier = m_forceK;
                                    return pm::RouteGrowthApplies(r, n);   // round 12d: any FG step-down Decide now asks for
                                }());
            if (!growOnly || change) m_cdPending = false;   // a content change still waiting keeps its own (paced) re-decide
            w.pace.Take();
            const pm::OsdWhy userSet = std::exchange(m_userSet, pm::OsdWhy::None);
            (void)w.nrCut.TakeRelease(); m_srReplace = false;   // W4g: one-shot (a choice that cannot apply now does not loop)
            if (m_cdHeld && cdDue && !change) { m_cdHeld = false; Log(std::format("d3d11: content {}: Auto decided again after the handover: the choice stays", m_cdCls)); }
            const double routeWasMs = m_routeSeen.ms;
            m_routeSeen.Take(w.route);
            // the route's own re-decide: the line names its measured cost and where Auto stopped (the harness reads it)
            const std::string routeLine = !routeDue ? std::string()
                : std::format("d3d11: Auto again ({}): x{} -> x{} [stopped at: {}]; predicted {:.1f} ms of {:.1f} ms budget{}", routeCounted
                                  ? std::format("held-frame route armed: its measured {:.1f} ms counted", pm::RouteMeanMs(m_src.route)) : std::string("held-frame route disarmed: its cost no longer counted"),
                              m_ps.multiplier, ps.multiplier, pm::stored::Bytes(c.stoppedAt), c.predictedMs, c.budgetMs, c.routeMs > 0 ? std::format(" (with the armed held-frame route's measured {:.1f} ms)", c.routeMs) : std::string());
            if (routeDue && !change) Log(routeLine + "; the choice stays");
            // round 12: a grown term's re-decide, the same way
            const std::string growLine = !growOnly ? std::string()
                : std::format("d3d11: the held-frame route's measured work grew to {:.1f} ms (counted before: {:.1f} ms): frame generation {} [stopped at: {}]; predicted {:.1f} ms of {:.1f} ms budget",
                              pm::RouteMeanMs(m_src.route), routeWasMs, change ? std::format("steps down to {}x q{} (was {}x q{})", ps.multiplier, c.fgQuality, m_ps.multiplier, m_choice.fgQuality) : std::format("still fits {}x", m_ps.multiplier),
                              pm::stored::Bytes(c.stoppedAt), c.predictedMs, c.budgetMs);
            if (growOnly && !change) {
                // what the new choice would change besides the multiplier (it waits: named so a log shows what runs)
                std::string rest;
                auto diff = [&](const char* n, auto a, auto b) { if (a != b) rest += std::format("{}{} {} -> {}", rest.empty() ? "" : ", ", n, a, b); };
                diff("method", m_ps.fgBackend, ps.fgBackend); diff("quality", m_ps.vfgQuality, ps.vfgQuality); diff("tier", m_ps.fgTier, ps.fgTier);
                diff("lite", m_ps.fgLite, ps.fgLite); diff("cut guard", m_ps.cutGuard, ps.cutGuard); diff("upscaler", m_ps.sr, ps.sr);
                diff("upscaler level", m_ps.srQuality, ps.srQuality); diff("held frames", m_ps.heldFrames, ps.heldFrames); diff("holds", m_ps.holdFlags, ps.holdFlags);
                diff("animation mode", m_ps.animationMode, ps.animationMode); diff("Neural Rendering", m_ps.nr, ps.nr); diff("deband", m_ps.deband, ps.deband);
                if (rest.empty() && std::memcmp(&ps, &m_ps, sizeof(ps)) != 0) rest = "other settings";
                Log(growLine + (rest.empty() ? std::string() : "; not applied now (" + rest + "): it waits for the next re-decide here (a content change or the route's switch)"));
            }
            if (change) {
                m_cdApplied = GetTickCount64();
                m_want = { ps, c, routeDue ? (routeCounted ? pm::OsdWhy::HeldArmed : pm::OsdWhy::HeldDisarmed) : growOnly ? pm::OsdWhy::HeldGrew : cdDue ? pm::OsdWhy::Content : paceDue ? pm::OsdWhy::SourceRate : (lateDue || breakDue) && userSet == pm::OsdWhy::None ? less || c.multiplier < m_choice.multiplier ? pm::OsdWhy::GpuOver : pm::OsdWhy::GpuRoom : userSet,
                           routeDue ? routeLine : growLine, std::format("d3d11: content {} -> Auto again: animation {}, x{}{}; Neural Rendering: {}", m_cdCls, c.animation ? (c.drawnCg ? "on (rendered CG)" : "on") : "off", c.multiplier,
                                                                        m_cdHeld ? " (held until after the handover)" : "", pm::stored::Bytes(c.cleanNote)) };
                m_cdHeld = false;
                // round 15a: pushcore's live path first (a multiplier no higher than the graph's own: the same graph, the upscaler and the
                // rest stay); anything it refuses is another graph: beside the running one while pictures play, else (a start, a seek) in place
                if (ApplyLive(ps)) Runs();
                else if (m_sinceOpen) {
                    const pm::GraphRoom room = pm::RoomBeside(m_open, w.out, uint32_t(ps.multiplier), w.retired);
                    if (room.freeIdle) CloseRetired(w);
                    if (room.fits) OpenNext(w, pm::ChangeOver::Kind::Change, ps);
                    else Keeps("has no room (" + room.Line() + ")");
                }
                else {
                    const pm::PlanSettings old = std::exchange(m_ps, ps); const pm::Choice oldC = std::exchange(m_choice, c);
                    const std::wstring dir = w.dllPath.substr(0, w.dllPath.find_last_of(L'\\'));
                    std::string why;
                    if (Acquire(dir, why)) Runs();
                    else { Log("d3d11: content change not applied (" + why + "): keeping the open settings"); m_ps = old; m_choice = oldC; if (!Acquire(dir, why)) { err = why; return PMENG_ERROR; } }
                }
            }
        }
        // the frame's own colour and HDR10 static metadata: reopen once if the guess was wrong (format of the pool stays;
        // tags follow the core). Unlike colour, a frame without static metadata means none (0), never the cached stream's.
        const std::array<float, 3> fm = { src.mastering_peak_nits, src.max_cll_nits, src.max_fall_nits };
        m_dv = pm::DvOfRpu(src.dovi, src.dovi_rpu_profile, src.dovi_bl_full_range != 0);   // the newest frame's Dolby Vision (Fill)
        const std::array<float, 3> om = { m_st.mastering_peak_nits, m_st.max_cll_nits, m_st.max_fall_nits };
        const std::array<int32_t, 4> fc = { src.range ? src.range : m_col[0], src.matrix != 2 && src.matrix ? src.matrix : m_col[1],
                                            src.primaries != 2 && src.primaries ? src.primaries : m_col[2], src.transfer != 2 && src.transfer ? src.transfer : m_col[3] };
        if (m_screens) m_screens->Playing(m_title, pm::hdr::TitleOf(fc[3] == 16, fc[3] == 18, false, src.dovi != 0), pmvs::MpvWindow);   // mpv hands no HDR10+ data over: such a title counts as HDR10, whose route is the same (tier.h)
        w.colours[std::make_tuple(m_st.width, m_st.height, m_st.fmt, m_st.fps_num, m_st.fps_den)] = { fc, fm };
        if (fc != m_col || fm != om) {
            if (!m_pending.empty() || m_sinceOpen > 0) { /* mid-stream colour change: keep going with the open core */ }
            else {
                Log(std::format("d3d11: colour {}/{}/{}/{} (mastering peak {} MaxCLL {} MaxFALL {}) differs from the guess: reopening", fc[0], fc[1], fc[2], fc[3], fm[0], fm[1], fm[2]));
                m_col = fc; m_st.mastering_peak_nits = fm[0]; m_st.max_cll_nits = fm[1]; m_st.max_fall_nits = fm[2]; m_src.hdr = IsHdr(fc[3]);
                m_ps = Ask(m_settings, m_choice);
                std::string why;
                if (!Acquire(W().dllPath.substr(0, W().dllPath.find_last_of(L'\\')), why)) { err = why; return PMENG_ERROR; }
            }
        }
        Lock();
        const int can = w.api->canSubmit(w.core);
        if (!can) { Unlock(); return PMENG_BUSY; }
        auto t = pmSized<PushCoreSubmitTiming>();
        // always named: a pair keeps the count it was given with when the graph's own changes live while pictures are inside
        if (!(t.pairMultiplier = uint32_t(w.pace.Next(m_ps.plan, m_ps.multiplier)))) t.pairMultiplier = w.out.multiplier;
        t.streamNow100ns = INT64_MIN;   // no presentation clock: the full group, always
        const bool disc = (flags & PMENG_SUBMIT_DISCONTINUITY) || m_sinceOpen == 0;
        const int r = w.api->submit(w.core, static_cast<ID3D11Texture2D*>(src.d3d11_texture), src.d3d11_slice, ptsUs * 10,
                                     disc ? PUSHCORE_SUBMIT_DISCONTINUITY : 0u, &t);
        if (r == PUSHCORE_OK) Handover(w, src, ptsUs * 10);
        if (r == PUSHCORE_OK && content && m_cdState >= 0) {
            // ContentDetect: the cell grid (+ the thumbnail about once a second) of this decoder texture on the GPU
            if (m_cdState == 0) {
                std::string why; content->Tell(w.film.account.notes);
                m_cdState = m_cd.Init(m_dev.Get(), m_st.width, m_st.height, m_st.fmt == PMENG_FMT_P010, m_limited, why) ? 1 : -1;
                if (m_cdState < 0) Log("d3d11: content not measured on the GPU: " + why);
            }
            if (m_cdState > 0) m_cd.Record(m_ctx.Get(), static_cast<ID3D11Texture2D*>(src.d3d11_texture), src.d3d11_slice, double(ptsUs) / 1e6, disc, *content);
        }
        Unlock();
        if (r == PUSHCORE_BUSY) return PMENG_BUSY;
        if (r != PUSHCORE_OK) { err = std::format("pushcore submit -> {}: {}", r, w.api->lastError(w.core)); return r == PUSHCORE_DEVICE_LOST ? PMENG_DEVICE_LOST : PMENG_ERROR; }
        m_map.Submitted(m_submitted, ptsUs * 10, t.pairMultiplier);   // what pushcore was given (w.lock is held)
        ++m_submitted; ++m_sinceOpen;
        LateLook(w);
        return PMENG_OK;
    }

    int Peek(pmeng_out_info& info, uint32_t timeoutMs) override
    {
        Warm& w = W();
        const ULONGLONG until = GetTickCount64() + timeoutMs;
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(w.lock);
                if (m_pending.empty()) {
                    PushCoreFrame fr[16]; uint32_t n = 0;
                    PushCore* src = w.over.Source(w.core);   // the old graph until its last frame
                    Lock();
                    (void)w.over.Drain(*w.api);
                    const int r = w.api->poll(src, fr, sizeof fr[0], 16, &n, 0);   // never wait while holding the decoder's lock
                    PushCoreStats ps{}; ps.structSize = sizeof(ps);
                    if (r == PUSHCORE_OK && !n && src != w.core && w.api->stats(src, &ps) == PUSHCORE_OK && ps.pendingFrames == 0) RetireOld(w, "drained");
                    Unlock();
                    if (r != PUSHCORE_OK && r != PUSHCORE_BUSY) { err = std::format("pushcore_poll -> {}: {}", r, w.api->lastError(src)); return PMENG_ERROR; }
                    if (src == w.core && n) SyncOutputInfo(w.api, w.core, w.out, [](const std::string& l) { Log("d3d11: " + l); });   // describe() then hands it on
                    for (uint32_t i = 0; i < n; ++i) {
                        if (w.over.Drops(w.core, src, fr[i].pts100ns)) { Lock(); w.api->presented(src, fr[i].lease, nullptr); Unlock(); continue; }
                        Item it; it.fr = fr[i]; it.core = src;
                        // by its timestamp (core_out_map.h): a held-frame span's outputs land on their own sources
                        uint64_t so = 0; uint32_t sub = 0, mul = 0;
                        if (!m_map.Map(fr[i].pts100ns, std::max<uint32_t>(w.out.multiplier, 1), so, sub, mul)) { Lock(); w.api->presented(src, fr[i].lease, nullptr); Unlock(); continue; }
                        it.info.source = so; it.info.subframe = sub; it.info.multiplier = mul;
                        it.info.generated = fr[i].kind == PUSHCORE_FRAME_REAL ? 0 : 1;
                        if (fr[i].kind == PUSHCORE_FRAME_REAL) ++m_realOut;
                        m_pending.push_back(it);
                        if (w.over.Last(src, fr[i])) RetireOld(w, "after its last frame");
                    }
                }
                if (!m_pending.empty()) { info = m_pending.front().info; return 1; }
            }
            if (timeoutMs == 0 || GetTickCount64() >= until) return 0;
            Sleep(1);
        }
    }

    int Write(const pmeng_image& dst) override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        if (m_pending.empty()) { err = "write without an output"; return PMENG_ERROR; }
        Item it = m_pending.front();
        m_pending.pop_front();
        if (dst.mem != PMENG_MEM_D3D11 || !dst.d3d11_texture) { w.api->presented(it.core, it.fr.lease, nullptr); err = "pushcore: expected a D3D11 output texture"; return PMENG_ERROR; }
        auto* out = static_cast<ID3D11Texture2D*>(dst.d3d11_texture);
        Lock();
        if (it.fr.readyFence && m_ctx4) m_ctx4->Wait(it.fr.readyFence, it.fr.readyValue);
        D3D11_TEXTURE2D_DESC sd = {}, dd = {};
        it.fr.texture->GetDesc(&sd);
        out->GetDesc(&dd);
        const UINT ow = std::min<UINT>(dst.width, it.fr.width ? it.fr.width : w.out.width), oh = std::min<UINT>(dst.height, it.fr.height ? it.fr.height : w.out.height);
        std::string e;
        bool ok;
        if (sd.Format == dd.Format) {
            D3D11_BOX box = { 0, 0, 0, ow, oh, 1 };
            m_ctx->CopySubresourceRegion(out, D3D11CalcSubresource(0, dst.d3d11_slice, dd.MipLevels), 0, 0, 0, it.fr.texture, 0, &box);
            ok = true;
        } else {
            ok = Draw(it.fr.texture, sd.Format, out, dd, dst.d3d11_slice, ow, oh, e);
        }
        if (ok && m_verify) Verify(it, sd, out, dd, dst.d3d11_slice, ow, oh);
        w.api->presented(it.core, it.fr.lease, m_ctx.Get());
        Unlock();
        if (!ok) { err = e; return PMENG_ERROR; }
        w.late.Picture({ .handoff = pm::Mono100ns() }, it.fr.pts100ns);   // no request time: here it always follows the last hand-over
        ++m_written;
        if (it.info.generated) ++m_generated;
        return PMENG_OK;
    }

    int Skip() override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        if (m_pending.empty()) return PMENG_OK;
        Lock();
        w.api->presented(m_pending.front().core, m_pending.front().fr.lease, nullptr);
        Unlock();
        m_pending.pop_front();
        return PMENG_OK;
    }
    uint32_t Pending() override
    {
        std::lock_guard<std::mutex> lk(W().lock);
        // the sources whose own slot has not come out (pushcore's look-ahead holds up to a dozen with held-frame re-timing)
        return uint32_t(m_pending.size()) + uint32_t(m_submitted > m_map.Done() ? m_submitted - m_map.Done() : 0);
    }
    int Flush() override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        Lock();
        ReturnAll();
        EndOld(w, "seek");
        w.over.ForgetDrop();
        w.late.Break(pm::MonoS());
        if (std::exchange(m_atSeek, false)) m_srReplace = true;   // a change that found no graph beside the running one: in place now, where nothing stops
        CloseRetired(w);   // a seek: a quiet moment
        const int r = w.api->flush(w.core);
        Unlock();
        m_realOut = m_submitted; m_map.Reset(m_submitted);
        m_sinceOpen = 0;
        if (r != PUSHCORE_OK) { err = std::format("pushcore_flush -> {}: {}", r, w.api->lastError(w.core)); return PMENG_ERROR; }
        return PMENG_OK;
    }
    std::string Stats() override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        PushCoreStats s{}; s.structSize = sizeof(s);
        std::string extra;
        if (w.core && w.api->stats(w.core, &s) == PUSHCORE_OK)
            extra = std::format("; pushcore: {} submitted, {} generated, {} skipped, {} busy, cut guard {} ({} cuts)", s.submitted, s.generated, s.skippedGenerated, s.busy,
                                s.cutGuardActive ? "on" : "off", s.cutGuardCuts);
        if (m_verify) extra += std::format("; verify: {} of {} written frames differ from pushcore's frame ({} not compared)", m_verifyBad, m_verifyN, m_verifySkip);
        return std::format("pushcore d3d11: {} sources, {} outputs ({} generated){}", m_submitted, m_written, m_generated, extra);
    }

private:
    struct Item { PushCoreFrame fr{}; pmeng_out_info info{}; PushCore* core = nullptr; };

    void Lock() { if (m_lock) m_lock(m_lockCtx); }
    void Unlock() { if (m_unlock) m_unlock(m_lockCtx); }
    void ReturnAll()
    {
        Warm& w = W();
        for (auto& it : m_pending) w.api->presented(it.core, it.fr.lease, nullptr);
        m_pending.clear();
    }

    // Round 15a: a re-decide's new settings through pushcore's live path (pushcore_applySettings), under w.lock: a frame
    // generation multiplier no higher than the running graph's own changes on that graph (PushCoreGpu.cpp
    // setLiveMultiplier), as do the parameters PushFPS applies live; no other graph. The pictures inside keep the count they
    // were given with (Submit). false = refused (another method, upscaler, holds, a higher multiplier): the graph runs on as it was.
    bool ApplyLive(const pm::PlanSettings& ps)
    {
        Warm& w = W();
        if (!w.core || w.over.Busy() || !w.api || w.device != m_dev.Get()) return false;
        const ULONGLONG t0 = GetTickCount64();
        Lock();
        int r = w.api->setSettings(w.core, &ps);
        if (r == PUSHCORE_OK) r = w.api->applySettings(w.core);
        auto oi = pmSized<PushCoreOutputInfo>();
        if (r == PUSHCORE_OK) w.api->outputInfo(w.core, &oi); else w.api->setSettings(w.core, &m_ps);
        Unlock();
        if (r != PUSHCORE_OK) return false;
        w.out = oi;
        Log(std::format("d3d11: core settings applied live (source frame {}) in {} ms: {}", m_submitted, GetTickCount64() - t0, w.out.description));
        return true;
    }
    // what the running graph's pictures cost (w.lock held); while another one opens, the settings here may be that one's
    void TimeFilm(const PushCoreStats& st)
    {
        Warm& w = W(); const int64_t now = pm::Mono100ns();
        w.film.Read(*w.api, w.core, now);
        if (w.over.Busy()) return;
        pm::CoreFilm::Runs r; r.set = m_ps; r.preset = m_settings.preset; r.core = m_gpu.core; r.w = w.out.width; r.h = w.out.height; r.film = m_src; r.display = m_disp; r.Plan(m_choice); r.Core(st);
        w.film.Tick(r, now, SayCosts);
    }
    // the wanted change runs (live, in place or after the handover): what plays is named by it from here (w.lock held)
    void Runs()
    {
        W().late.Restart();   // the pictures before it say nothing of what plays now
        Warm& w = W();
        m_ps = m_want.ps; m_choice = m_want.choice; w.settings = BytesOf(m_ps);
        w.route.Hold(double(GetTickCount64()) / 1000.0);   // round 12c: the new graph's route shares refill first
        if (!m_want.cause.empty()) Log(m_want.cause);
        Log(m_want.line);
        Tell(m_want.why);
    }
    void Keeps(const std::string& why)   // the one rule with no second graph left: the user's own change does not wait, the player opens the filter again
    {
        const bool again = pm::WayOf({ .user = m_want.why == pm::OsdWhy::Setting, .room = false }) == pm::Way::Reopen;
        m_reopen |= again; m_atSeek = true;
        Log("d3d11: the new graph " + why + ": the running one plays on; " + (again ? "the filter is opened again now" : "the change waits for the next seek"));
    }

    bool Acquire(const std::wstring& coreDir, std::string& why)
    {
        Warm& w = W();
        PushCoreStreamInfo si = {};
        si.structSize = sizeof(si);
        si.width = m_st.width; si.height = m_st.height;
        si.format = m_st.fmt == PMENG_FMT_P010 ? PUSHCORE_INPUT_P010 : PUSHCORE_INPUT_NV12;
        si.fpsNum = m_st.fps_num; si.fpsDen = m_st.fps_den;
        si.range = m_col[0]; si.matrix = m_col[1]; si.primaries = m_col[2]; si.transfer = m_col[3];
        si.masteringPeakNits = m_st.mastering_peak_nits; si.maxCllNits = m_st.max_cll_nits; si.maxFallNits = m_st.max_fall_nits;
        si.displayHdr = m_disp.hdr ? 1u : 0u;
        const std::wstring shaders = coreDir + L"\\shaders";
        m_open = { w.api, m_dev, si, m_runtimeRoot.empty() ? coreDir : m_runtimeRoot, DirExists(shaders) ? shaders : std::wstring(), CoreLogPath(), [](const std::string& line) { Log("d3d11: " + line); } };
        const std::vector<uint8_t> settings = BytesOf(m_ps);
        std::vector<uint8_t> key(reinterpret_cast<const uint8_t*>(&si), reinterpret_cast<const uint8_t*>(&si) + sizeof(si));
        const ULONGLONG t0 = GetTickCount64();
        const char* how = "open (cold)";
        Lock();
        // round 8b: the player's file number (the file option; mpv re-creates this filter on every seek with the same one): a
        // new number = a new file, and a reused core's route gate starts from zero (every decision from THIS video); the
        // same file with a core closed and opened again (the content re-decide's quick graph reopen, a failed reload)
        // hands the gate on through the host (pushcore_routeState before the close, pushcore_routeAdopt after the open:
        // one core alive at a time, the close order unchanged). No number (a user's own --vf): as before.
        const bool newFile = !m_file.empty() && w.fileSeen && m_file != w.file;
        w.file = m_file; w.fileSeen = true;
        std::vector<uint8_t> gate;
        auto keepGate = [&] {
            if (!w.api->routeState || !w.core || newFile || !(w.device == m_dev.Get() && w.key == key)) return;
            uint8_t b[PUSHCORE_ROUTE_STATE_MAX]; uint32_t n = 0;
            if (w.api->routeState(w.core, b, sizeof(b), &n) == PUSHCORE_OK) gate.assign(b, b + n);
        };
        if (w.core && w.Quick() && !(w.device == m_dev.Get() && w.key == key && w.settings == settings)) {
            // the quick graph cannot take other settings (a reload there would start NGX inline): open again
            keepGate();
            DropOver(w); w.api->close(w.core); w.core = nullptr; how = "reopen (quick start dropped)";
        }
        if (w.core && w.device == m_dev.Get() && w.key == key) {
            if (w.settings == settings) { w.api->flush(w.core); how = w.Quick() ? "flush (quick graph reused, the full graph follows)" : "flush (warm core reused)"; }
            else if (w.api->setSettings(w.core, &m_ps) == PUSHCORE_OK && w.api->reload(w.core) == PUSHCORE_OK) { how = "setSettings + reload (warm)"; }
            else { keepGate(); w.api->close(w.core); w.core = nullptr; }
            if (w.core && newFile && w.api->routeReset) { w.api->routeReset(w.core); Log("d3d11: a new file: the route's gate starts from zero"); }
        } else if (w.core) {
            DropOver(w);
            w.api->close(w.core); w.core = nullptr; how = "reopen (stream or device changed)";
        }
        if (!w.core) {
            std::string qwhy;
            if (QuickWanted(w, qwhy)) {
                PushCoreSettings qs = m_ps;
                qs.srMethod = PUSHCORE_SR_METHOD_NIS; qs.nr = 0;
                uint32_t flags = PUSHCORE_FLAG_NO_WARM_CACHE;   // the quick graph has no NGX stage; the full graph keeps the cache
                // NVIDIA Image Scaling (round 10, the user's "Use NIS", as the filter); Route B (the driver's RTX VSR through
                // the D3D11 video processor where it answers) only with PUSHMPC_FILTER_QuickVsr=1, for A/B runs
                wchar_t qv[8] = {};
                const bool quickVsr = pm_env_w(L"PUSHMPC_FILTER_QuickVsr", qv, 8) && qv[0] == L'1';
                if (quickVsr) flags |= PUSHCORE_FLAG_QUICK_VSR;
                // round 8 ("Wait for the full setup."): the held-frame route waits for the full graph (Handover)
                if (w.api->routeHandover) flags |= PUSHCORE_FLAG_QUICK_GRAPH;
                std::string qerr;
                w.core = m_open(qs, flags, qerr);
                if (w.core && quickVsr) {
                    PushCoreStats qs = {}; qs.structSize = sizeof(qs);
                    if (w.api->stats(w.core, &qs) == PUSHCORE_OK) Log(std::string("d3d11: quick graph upscales with ") + (qs.quickVsr ? "the driver's RTX VSR (D3D11 video processor; PUSHMPC_FILTER_QuickVsr 1)" : "NVIDIA Image Scaling (driver RTX VSR did not answer)"));
                } else if (w.core) Log("d3d11: quick graph upscales with NVIDIA Image Scaling (the driver's RTX VSR only with PUSHMPC_FILTER_QuickVsr 1)");
                if (w.core) { how = "open (cold): quick graph, the full graph follows"; OpenNext(w, pm::ChangeOver::Kind::FastStart, m_ps); }
                else Log("d3d11: quick graph did not open (" + qerr + "): the full graph opens now");
            } else Log("d3d11: quick start not used (" + qwhy + ")");
            std::string oerr;
            if (!w.core) {
                w.core = m_open(m_ps, 0, oerr);
                if (w.core) w.fullOpened = true;
            }
            if (!w.core) { Unlock(); why = "pushcore_open: " + oerr; return false; }
            // round 8b: the gate of the core closed above for this same file, before the new core's first frame
            if (!gate.empty() && w.api->routeAdopt) {
                const int ar = w.api->routeAdopt(w.core, gate.data(), uint32_t(gate.size()));
                Log(ar == PUSHCORE_OK ? std::string("d3d11: the route's gate of the core before (the same file) handed to the reopened core") : std::format("d3d11: pushcore_routeAdopt -> {}: the reopened core measures afresh", ar));
            }
        }
        w.device = m_dev.Get(); w.key = key; w.settings = settings;
        w.out = pmSized<PushCoreOutputInfo>();
        w.api->outputInfo(w.core, &w.out);
        Unlock();
        m_sinceOpen = 0; m_realOut = m_submitted; m_map.Reset(m_submitted); w.film.Graph(pm::Mono100ns());
        // round 10: the source frames submitted before this core (re)start, so a judge can count the generated frames per
        // multiplier when Auto changes it mid-stream (the held-frame route counted / gone)
        Log(std::format("d3d11: core {} (source frame {}) in {} ms: {}", how, m_submitted, GetTickCount64() - t0, w.out.description));
        return true;
    }

    // as the filter's QuickStartWanted: NVIDIA, frame generation that starts without NGX, an NGX stage in the full graph
    // (RTX VSR / Neural Rendering), no RTX Video HDR, and no full graph opened before in this process (its NGX core is warm)
    bool QuickWanted(const Warm& w, std::string& why) const
    {
        wchar_t v[8] = {};
        if (pm_env_w(L"PUSHMPC_FILTER_QuickStart", v, 8) && v[0] == L'0') { why = "switched off (QuickStart 0)"; return false; }
        // PUSHMPC_TEST_QUICK_ANY_GPU=1 (tests only: the stub core on WARP): no GPU and no warm-core condition
        wchar_t anyGpu[8] = {};
        const bool test = pm_env_w(L"PUSHMPC_TEST_QUICK_ANY_GPU", anyGpu, 8) && anyGpu[0] == L'1';
        pm::GpuAdapter ad;
        if (!test && (!pm::AdapterOfDevice(m_dev.Get(), ad) || !pm::NvidiaRuntimes(ad.family))) { why = "not an NVIDIA GPU"; return false; }
        if (m_ps.multiplier < 2) { why = "no frame generation"; return false; }
        if (m_ps.fgBackend != PUSHCORE_FG_VFG && m_ps.fgBackend != PUSHCORE_FG_NVOF && m_ps.fgBackend != PUSHCORE_FG_FSR) { why = "the frame generation method needs NGX"; return false; }
        if (m_ps.videoHdr) { why = "RTX Video HDR sets the output signal"; return false; }
        if (!((m_ps.sr && m_ps.srMethod == PUSHCORE_SR_METHOD_RTX) || m_ps.nr)) { why = "no NGX stage: the full graph opens fast"; return false; }
        if (w.fullOpened && !test) { why = "a full graph opened before in this mpv: its NGX core is warm"; return false; }
        return true;
    }
    // the graph that is to take over, beside the core: pushcore's open with the GPU-only warm-up, no decoder lock (w.lock held)
    void OpenNext(Warm& w, pm::ChangeOver::Kind kind, const PushCoreSettings& ps)
    {
        w.quickTick = GetTickCount64();
        pm::OpenNext(w.over, kind, {}, m_open, ps,
            [api = w.api](PushCore* c) { CloseAsync(api, c, "the graph that was to take over (no longer wanted)"); },
            [](const pm::BesideEnd& e) {
                if (!e.tried) return;
                Log(std::format("d3d11: another graph {} beside the running one in {:.0f} ms{}", e.opened ? "opened" : "did not open", e.ms, e.err.empty() ? "" : ": " + e.err));
                if (e.kept && e.opened) { Warm& w = W(); std::lock_guard<std::mutex> lk(w.lock); w.fullOpened = true; }
            });
    }
    // at a submit (w.lock and the decoder lock held; source frame pts just went into the running graph): the graph that is expected takes over
    void Handover(Warm& w, const pmeng_image& src, int64_t pts100ns)
    {
        using Over = pm::ChangeOver;
        const bool change = w.over.Expects(Over::Kind::Change);
        auto t = pmSized<PushCoreSubmitTiming>();
        t.streamNow100ns = INT64_MIN;
        const Over::Taken took = w.over.AtSubmit(*w.api, w.core, w.out, static_cast<ID3D11Texture2D*>(src.d3d11_texture), src.d3d11_slice, pts100ns, t,
                                                 [](PushCoreSubmitTiming&) {}, [&](PushCore* c) { CloseAsync(w.api, c, "the graph that was to take over"); });
        if (took.step == Over::Step::Nothing) return;
        if (change) {
            if (took.step == Over::Step::Stays) return Keeps(took.why);
            Log(std::format("d3d11: change over at {:.3f} s (source frame {}), {} ms after the change was decided, the open {:.0f} ms: {} ({}x{} x{}; before {}x{} x{})", pts100ns / 1e7, m_submitted,
                GetTickCount64() - w.quickTick, took.openMs, w.out.description, w.out.width, w.out.height, w.out.multiplier, took.before.width, took.before.height, took.before.multiplier));
            return Runs();
        }
        if (took.step == Over::Step::Stays) Log("d3d11: quick start: the full graph " + took.why + ": the quick graph stays");
        else {
            if (w.api->routeHandover) Log(took.gate == PUSHCORE_OK ? std::string("d3d11: quick start: the held-frame route's gate goes from the quick graph to the full graph") : std::format("d3d11: quick start: pushcore_routeHandover -> {}: the full graph measures afresh", took.gate));
            Log(std::format("d3d11: quick start: handover at {:.3f} s, {} ms after the quick graph opened: {} ({}x{} x{}; quick graph {}x{} x{})", pts100ns / 1e7,
                GetTickCount64() - w.quickTick, w.out.description, w.out.width, w.out.height, w.out.multiplier, took.before.width, took.before.height, took.before.multiplier));
        }
        Tell();
    }
    // a seek, or the end: the old graph's remaining pictures go, and so does it (w.lock and the decoder lock held)
    void EndOld(Warm& w, const char* why)
    {
        PushCore* const old = w.over.Old();
        if (!old) return;
        PushCoreFrame of[16]; uint32_t on = 0;
        while (w.api->poll(old, of, sizeof of[0], 16, &on, 0) == PUSHCORE_OK && on) { for (uint32_t i = 0; i < on; ++i) w.api->presented(old, of[i].lease, nullptr); on = 0; }
        RetireOld(w, why);
    }
    void RetireOld(Warm& w, const char* why)
    {
        w.over.Retire(*w.api, w.core, [&](PushCore* old) {
            CloseRetired(w);
            w.retired = old;
            Log(std::format("d3d11: the old graph retired ({}); it closes at the next seek or close", why));
        }, [](const std::string& line) { Log("d3d11: " + line); });
    }

    // what plays, for the app (w.lock held); not while the quick graph runs: it is on its way out, and no choice of Auto's
    void Tell(pm::OsdWhy why = pm::OsdWhy::None, const PushCoreStats* read = nullptr)
    {
        Warm& w = W(); PushCoreStats st{}; st.structSize = sizeof(st);
        if (!w.core || w.Quick() || (!read && w.api->stats(w.core, &st) != PUSHCORE_OK)) return;
        pmeng_output o{}; Fill(o);
        pm::live::Held::One().Say(pm::live::CoreFacts(read ? *read : st, w.out, m_ps, o.multiplier, m_st.width, m_st.height, m_src.fps, m_src.hdr, m_gpu), why);
    }
    int Describe(pmeng_output& out) override { std::lock_guard<std::mutex> lk(W().lock); Fill(out); return 1; }
    void Fill(pmeng_output& out)   // w.lock held
    {
        const PushCoreOutputInfo& oi = W().out;
        out.mem = PMENG_MEM_D3D11;
        out.fmt = PmFmtOfDxgi(oi.dxgiFormat);
        if (out.fmt == PMENG_FMT_NONE) out.fmt = oi.hdrOutput ? PMENG_FMT_X2BGR10 : PMENG_FMT_BGRA;
        // a guessed SDR stream that might turn out HDR at the first frame keeps the 10-bit pool (the copy pass converts)
        out.width = oi.width ? oi.width : m_st.width;
        out.height = oi.height ? oi.height : m_st.height;
        out.multiplier = std::clamp<uint32_t>(m_ps.plan && oi.multiplier > 1 ? W().pace.Nominal(m_src.fps, m_ps.plan, m_ps.multiplier) : oi.multiplier ? oi.multiplier : m_ps.multiplier, 1, PUSHCORE_MAX_MULTIPLIER);
        const bool hdr = oi.hdrOutput != 0;
        out.hdr_output = hdr ? 1 : 0;
        out.range = 2;                    // AVCOL_RANGE_JPEG (full)
        out.matrix = 0;                   // AVCOL_SPC_RGB
        out.primaries = hdr ? 9 : 1;      // BT.2020 / BT.709
        out.transfer = hdr ? 16 : 13;     // SMPTE 2084 / IEC 61966-2-1 (sRGB)
        // the source's HDR side data per the hosts' one rule (side_trace.h): an HLG source turned PQ, a curved picture or a
        // Dolby Vision profile not known (before the first frame, an older filter) drops the per-frame metadata; curved:
        // the core's static block replaces the source's (vf_pushmpc.c)
        const pm::OutputSide rule = pm::OutputSideRule(m_dv, hdr && m_col[3] == 18, hdr && oi.hdrMetaRewritten);
        out.keep_dynamic_hdr = hdr && rule.dv == pm::DvRpu::Keep && !rule.rewritten ? 1 : 0;
        out.replace_static_hdr = rule.rewritten ? 1 : 0;
        out.reopen = m_reopen ? 1 : 0;
        if (hdr) {
            out.mastering_peak_nits = float(oi.hdr10Metadata.maxMasteringLuminance);
            out.mastering_min_nits = float(oi.hdr10Metadata.minMasteringLuminance) / 10000.0f;
            out.max_cll_nits = oi.hdr10Metadata.maxContentLightLevel;
            out.max_fall_nits = oi.hdr10Metadata.maxFrameAverageLightLevel;
        }
        std::snprintf(out.engine, sizeof(out.engine), "pushcore");
        std::snprintf(out.description, sizeof(out.description), "%s%s", oi.description, pm::stored::Bytes(W().lostSr.Status()).c_str());
    }

    bool Draw(ID3D11Texture2D* src, DXGI_FORMAT srcFmt, ID3D11Texture2D* dst, const D3D11_TEXTURE2D_DESC& dd, UINT slice, UINT w, UINT h, std::string& e)
    {
        if (!m_vs) {
            ComPtr<ID3DBlob> vsb, psb, eb;
            if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "pushmpc_copy", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &eb)) ||
                FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "pushmpc_copy", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &eb)) ||
                FAILED(m_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &m_vs)) ||
                FAILED(m_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &m_ps5))) {
                e = std::string("copy shader: ") + (eb ? static_cast<const char*>(eb->GetBufferPointer()) : "compile failed");
                m_vs.Reset();
                return false;
            }
        }
        ComPtr<ID3D11ShaderResourceView>& srv = m_srv[src];
        if (!srv) {
            D3D11_SHADER_RESOURCE_VIEW_DESC d = {};
            d.Format = srcFmt; d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; d.Texture2D.MipLevels = 1;
            if (FAILED(m_dev->CreateShaderResourceView(src, &d, &srv))) { e = "SRV on pushcore's output failed"; m_srv.erase(src); return false; }
        }
        ComPtr<ID3D11RenderTargetView> rtv;
        D3D11_RENDER_TARGET_VIEW_DESC r = {};
        r.Format = dd.Format;
        if (dd.ArraySize > 1) { r.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY; r.Texture2DArray.FirstArraySlice = slice; r.Texture2DArray.ArraySize = 1; }
        else r.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(m_dev->CreateRenderTargetView(dst, &r, &rtv))) { e = "RTV on the output texture failed (needs D3D11_BIND_RENDER_TARGET)"; return false; }
        // The pass gets its own complete pipeline state, recorded on a deferred context (which starts from the default
        // state) and run with the immediate context's state restored, as the MPC-HC filter's Draw: mpv's renderer
        // (libplacebo) shares this immediate context and leaves its own state bound, among it a rasterizer state with
        // the scissor test on and a scissor rectangle of the window's size. A draw that inherited it wrote only that
        // corner of the frame: the rest kept an older frame, or black in a pool texture never written whole (the
        // flicker in PushMPC's own mpv). Nothing of mpv's state changes either.
        if (!m_def && !m_noDef && FAILED(m_dev->CreateDeferredContext(0, &m_def))) {
            m_noDef = true;
            Log("d3d11: no deferred context on this device: the copy pass sets its whole state on the immediate context");
        }
        ID3D11DeviceContext* c = m_def ? m_def.Get() : m_ctx.Get();
        D3D11_VIEWPORT vp = { 0, 0, float(w), float(h), 0, 1 };
        ID3D11RenderTargetView* rt = rtv.Get();
        ID3D11ShaderResourceView* sr = srv.Get();
        c->OMSetRenderTargets(1, &rt, nullptr);
        c->RSSetViewports(1, &vp);
        c->RSSetState(nullptr);                                  // solid, no scissor test
        c->OMSetBlendState(nullptr, nullptr, 0xffffffff);        // no blending, every channel written
        c->OMSetDepthStencilState(nullptr, 0);
        c->IASetInputLayout(nullptr);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(m_vs.Get(), nullptr, 0);
        c->HSSetShader(nullptr, nullptr, 0);
        c->DSSetShader(nullptr, nullptr, 0);
        c->GSSetShader(nullptr, nullptr, 0);
        c->SOSetTargets(0, nullptr, nullptr);
        c->SetPredication(nullptr, FALSE);
        c->PSSetShader(m_ps5.Get(), nullptr, 0);
        c->PSSetShaderResources(0, 1, &sr);
        c->Draw(3, 0);
        if (m_def) {
            ComPtr<ID3D11CommandList> cl;
            if (FAILED(m_def->FinishCommandList(FALSE, &cl))) { e = "the copy pass's command list failed"; m_def.Reset(); return false; }
            m_ctx->ExecuteCommandList(cl.Get(), TRUE);   // TRUE: mpv's state on the immediate context as it was
        } else {
            ID3D11ShaderResourceView* nullSrv = nullptr; ID3D11RenderTargetView* nullRt = nullptr;
            m_ctx->PSSetShaderResources(0, 1, &nullSrv);
            m_ctx->OMSetRenderTargets(1, &nullRt, nullptr);
        }
        if (m_srv.size() > 64) m_srv.clear();   // pushcore's ring is small; guard against a growing map anyway
        return true;
    }

    // PUSHMPC_ENGINE_VERIFY=1 (tests, e.g. the GPU harness's nativefix NF4): the written output against pushcore's frame
    // it came from, read back in three 64 x 64 blocks (top left, centre, bottom right) on the CPU, per pixel as the
    // mean of R, G and B in 0..1 (channel order and bit depth do not matter): a stale or black output, or one written
    // only in part (the scissor rectangle the copy pass once inherited from mpv's renderer), differs by far more than
    // one 8-bit code. Formats it cannot read are counted as not compared.
    static bool ReadNorm(DXGI_FORMAT f, const uint8_t* p, float& v)
    {
        auto half = [](uint16_t h) {
            const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
            const float x = e == 0 ? std::ldexp(float(m), -24) : e == 31 ? 65504.0f : std::ldexp(float(m | 1024u), int(e) - 25);
            return (h & 0x8000u) ? -x : x;
        };
        switch (f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            v = (float(p[0]) + float(p[1]) + float(p[2])) / (3.0f * 255.0f); return true;
        case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS: {
            uint32_t x; std::memcpy(&x, p, 4);
            v = (float(x & 1023u) + float((x >> 10) & 1023u) + float((x >> 20) & 1023u)) / (3.0f * 1023.0f); return true; }
        case DXGI_FORMAT_R16G16B16A16_FLOAT: {
            uint16_t h[3]; std::memcpy(h, p, 6);
            v = (half(h[0]) + half(h[1]) + half(h[2])) / 3.0f; return true; }
        default: return false;
        }
    }
    bool ReadBlock(ID3D11Texture2D* t, UINT sub, DXGI_FORMAT f, UINT x0, UINT y0, UINT n, std::vector<float>& out)
    {
        float probe = 0; const uint8_t zero[8] = {};
        if (!ReadNorm(f, zero, probe)) return false;
        ComPtr<ID3D11Texture2D>& st = m_verifyStage[f];
        if (!st) {
            D3D11_TEXTURE2D_DESC d = {}; d.Width = d.Height = 64; d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1;
            d.Format = f; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(m_dev->CreateTexture2D(&d, nullptr, &st))) { m_verifyStage.erase(f); return false; }
        }
        D3D11_BOX box = { x0, y0, 0, x0 + n, y0 + n, 1 };
        m_ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, t, sub, &box);
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (FAILED(m_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        const UINT bpp = f == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4;
        out.resize(size_t(n) * n);
        for (UINT y = 0; y < n; ++y)
            for (UINT x = 0; x < n; ++x) ReadNorm(f, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch + size_t(x) * bpp, out[size_t(y) * n + x]);
        m_ctx->Unmap(st.Get(), 0);
        return true;
    }
    void Verify(const Item& it, const D3D11_TEXTURE2D_DESC& sd, ID3D11Texture2D* out, const D3D11_TEXTURE2D_DESC& dd, UINT slice, UINT ow, UINT oh)
    {
        const UINT n = std::min<UINT>(64, std::min(ow, oh));
        const UINT xs[3] = { 0, (ow - n) / 2, ow - n }, ys[3] = { 0, (oh - n) / 2, oh - n };
        static const char* names[3] = { "top left", "centre", "bottom right" };
        std::vector<float> a, b;
        float worst = 0; int where = -1;
        for (int k = 0; k < 3; ++k) {
            if (!ReadBlock(it.fr.texture, 0, sd.Format, xs[k], ys[k], n, a) || !ReadBlock(out, D3D11CalcSubresource(0, slice, dd.MipLevels), dd.Format, xs[k], ys[k], n, b)) { ++m_verifySkip; return; }
            for (size_t i = 0; i < a.size(); ++i) if (const float d = std::abs(a[i] - b[i]); d > worst) { worst = d; where = k; }
        }
        ++m_verifyN;
        if (worst <= 1.0f / 255.0f) return;
        if (++m_verifyBad <= 10) Log(std::format("verify: output {} (source {}, {} {}) differs from pushcore's frame: {} block off by {:.3f} (formats {} -> {})", m_written, it.info.source,
                                                 it.info.generated ? "generated" : "real", it.fr.subframe, names[where], worst, int(sd.Format), int(dd.Format)));
    }

    bool m_owns = false;
    bool m_assumedCaps = false;     // pushcore_capabilities did not answer: Auto judged the adapter (R-MN1)
    std::wstring m_runtimeRoot;
    pm::GraphOpen m_open;   // how a graph for this stream opens
    std::string m_file;   // round 8b: the file option (pmeng_module.cpp: file=, else the scripts' side file); "" = not given: as before
    ComPtr<ID3D11Device> m_dev;
    ComPtr<ID3D11DeviceContext> m_ctx;
    ComPtr<ID3D11DeviceContext4> m_ctx4;
    void (*m_lock)(void*) = nullptr;
    void (*m_unlock)(void*) = nullptr;
    void* m_lockCtx = nullptr;
    pmeng_stream m_st{};
    std::array<int32_t, 4> m_col{};
    std::atomic<pm::DvIn> m_dv{ pm::DvIn::Unknown };   // the source's Dolby Vision by the newest submitted frame
    pm::Settings m_settings;
    pm::Source m_src;
    pm::Display m_disp;
    std::shared_ptr<pm::hdr::ScreenHost> m_screens; std::shared_ptr<pm::hdr::Title> m_title;   // the player's screens; what plays, until this engine goes
    pm::display::OutputLuminance m_light;   // the screen's light at the open: SDR to HDR's curve and Veyra's HDR curve are scaled to it
    // Auto's plan under what the film gave up: at most so many pictures a frame, the preset's list walked down to that code (0, 0: nothing). since: what happened, for the
    // count (count.h); beside: next to what runs, else as if nothing ran
    pm::Choice Under(int most, int code, const pm::step::Since& since, bool beside = true) const
    {
        pm::Settings u = m_settings; u.autoCap = most;
        pm::Running run = pm::step::State{ m_owns && beside, m_ps.fgBackend, m_ps, false, false, code, 0 }.running(); run.ladderUpCap = code;
        const auto plan = [&](const pm::Settings& x, const pm::Running& r) { return W().pace.Decide(m_src, [&](const pm::Source& s) { return pm::Decide(pm::ForRoute(x, pm::kRoutePcMpv), s, m_disp, W().film.costs, m_gpu, r); }); };
        return pm::step::PlanCount(since, m_choice, u, run, plan);
    }
    pm::Choice DecideNow(const pm::step::Since& since) { m_filmMost = W().late.Cap(); m_filmCode = W().late.Code(); return Under(m_filmMost, m_filmCode, since); }
    pm::PlanSettings Ask(const pm::Settings& s, pm::Choice& c) const   // this route's one translation (and the tests' fixed multiplier over it)
    {
        pm::PlanSettings p = pmvs::ToCore(s, c, m_disp, m_src.w, m_src.h, m_src.hdr, m_disp.hdr, pm::kRoutePcMpv, m_light);
        if (m_forceK) { p.multiplier = uint32_t(m_forceK); p.plan = 0; }
        else if (p.plan && W().core) {   // the graph that really runs cannot change its count live (or an older core): one fixed count, the plan's
            PushCoreStats st{}; st.structSize = sizeof(st);
            pm::LivePlanOf(p, c, W().api->stats(W().core, &st) == PUSHCORE_OK ? int(st.liveMultiplierMax) : 0);
        }
        return p;
    }
    pm::Choice m_choice;
    pm::Gpu m_gpu;
    bool m_limited = true;
    // ContentDetect: the GPU pass (d3d11_content.h) and the measured class waiting for the next submit
    D3D11ContentTap m_cd;
    int m_cdState = 0;   // 0 not set up, 1 running, -1 failed (logged once)
    int m_cdCls = 0; bool m_cdCg = false, m_cdPending = false, m_cdHeld = false; float m_cdConf = 0.f;
    ULONGLONG m_cdApplied = 0;
    Options m_options;             // the filter's own options: over the stored settings at every read
    pmvs::SettingsWatch m_watch;   // the user's changes while the file plays
    std::optional<pm::DisplayReader> m_screen; uint32_t m_screenSeen = 0;   // from the first Set on
    bool m_reopen = false;   // the user's setting needs a new open
    int m_filmMost = 0, m_filmCode = 0; uint32_t m_filmBreaks = 0;   // what the film had given up when Auto last decided, and its breaks so far
    double m_groupMs = -1;                // a full group's graphics time, as pushcore last measured it; -1: not measured
    pm::OsdWhy m_userSet = pm::OsdWhy::None;   // one re-decide is due at once: the user changed a setting or his screen
    bool m_srReplace = false;   // one re-decide is due at once: the running graph lost its upscaler, or a change waited for a seek
    struct Wanted { pm::PlanSettings ps{}; pm::Choice choice; pm::OsdWhy why = pm::OsdWhy::None; std::string cause, line; } m_want;   // the newest change: its graph may still open
    bool m_atSeek = false;      // it found no graph beside the running one
    ULONGLONG m_goneTick = 0;   // round 15a: when the route's disarm was taken (0 = none waiting for its re-decide)
    static constexpr ULONGLONG kRedecideMs = 10000;
    static constexpr ULONGLONG kRoutePollMs = 1000;   // the route's state read once a second (the filter's Auto tick)
    pm::RouteSeen m_routeSeen;                        // what of the route this instance's last decision counted (Warm::route)
    pm::PlanSettings m_ps{};
    int m_forceK = 0;
    std::deque<Item> m_pending;
    uint64_t m_submitted = 0, m_realOut = 0, m_sinceOpen = 0, m_written = 0, m_generated = 0;
    pmeng_core::OutMap m_map;   // outputs -> sources by timestamp (core_out_map.h)
    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_ps5;
    ComPtr<ID3D11DeviceContext> m_def;   // the copy pass's own state (Draw)
    bool m_noDef = false;
    bool m_verify = false;               // PUSHMPC_ENGINE_VERIFY=1 (Verify)
    uint64_t m_verifyN = 0, m_verifyBad = 0, m_verifySkip = 0;
    std::map<DXGI_FORMAT, ComPtr<ID3D11Texture2D>> m_verifyStage;
    std::map<ID3D11Texture2D*, ComPtr<ID3D11ShaderResourceView>> m_srv;
};

} // namespace

Backend* OpenD3D11(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
{
    auto* b = new D3D11Backend();
    if (!b->Init(dev, st, o, out, why)) { delete b; return nullptr; }
    return b;
}

} // namespace pme
