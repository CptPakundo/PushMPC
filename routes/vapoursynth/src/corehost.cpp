// pushmpc.Enhance: the process-wide pushcore host (see corehost.h).
#include "../../../base/env.h"   // the one environment reader
#include "corehost.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cstring>
#include <format>
#include <thread>
#include "vslog.h"
#include "../../../logic/content/content_detect.h"   // IsHdrTransfer
#include "../../../platform/core/player_core.h"   // the one way to load the core
#include "../../../platform/gpu/adapter.h"   // the one adapter read
#include "../../../platform/display/vrr_switch.h"   // variable refresh for the player alone
#include "../../../platform/display/hdr_host.h"   // the player's screens (the HDR calibration pin, HDR10+ Gaming) of VapourSynth, VLC and Kodi
#include "../../../platform/display/vrr_active.h"   // ProcessPlayerWindow
#include "pushmpc/pushcore_outinfo.h"   // SyncOutputInfo: the one re-read of the output info by its generation
#include "../../../logic/settings/route_tells.h"   // CoreStages
#include "../../../logic/settings/core_fill.h"   // HDRC-2d6: pm::GraphPart, the live-only class (DecideReuse: Live)

namespace pmvs {

CoreHost& CoreHost::Get()
{
    static CoreHost* h = new CoreHost();   // never destroyed: the warm core outlives every script (VapourSynthPluginInit2 keeps the plugin loaded)
    return *h;
}

// ------------------------------------------------------------------------------------------------ SEH wrappers
// pushcore calls that may raise (an NVIDIA stack failure), in functions without C++ unwinding
static int SehCaps(const PushCoreApi* a, uint64_t luid, const wchar_t* root, PushCoreCaps* c)
{
    __try { return a->capabilities(luid, root, c); } __except (EXCEPTION_EXECUTE_HANDLER) { return PUSHCORE_ERROR; }
}

// ------------------------------------------------------------------------------------------------ load
bool CoreHost::Load(const HostPaths& paths, std::string& err)
{
    if (m_api) return true;
    m_paths = paths;
    const std::wstring dll = pm::CoreFile(paths.coreDir);
    m_loaded = pm::LoadPlayerCore(dll, paths.runtimeDir);
    if (!m_loaded) { err = m_loaded.why; return false; }
    const PushCoreApi* const core = pm::LockedCore::Round(m_loaded.api, m_player);
    m_api = paths.film ? pm::BoundedCore::Over(*core, m_player, [this](const PushCoreStreamInfo& si, pm::BoundedCore::Graphs graph) { return BoundOf(si, std::move(graph)); }) : core;
    Log(std::format("loaded {} (interface {} to {}), runtime {}", Narrow(dll), m_api->oldest, m_api->now, Narrow(paths.runtimeDir)));
    return true;
}
// the patience of a film of this stream; what happens when it runs out: Left
pm::BoundedCore::Bound CoreHost::BoundOf(const PushCoreStreamInfo& si, pm::BoundedCore::Graphs graph)
{
    return pm::BoundedCore::ForFilm(si, [this, graph = std::move(graph)](const std::string& why, bool ends) { if (ends) Log("a graph of pushcore at its end: " + why); else Left(*graph); });
}
// a call of this graph has not come back. The one that runs: the log and the status text say so, and the caller goes on without it. The old one, whose last pictures were still to come: the
// running one's show from here on. Another one, idle or not yet running: the film has its pictures
void CoreHost::Left(PushCore* graph)
{
    if (graph && graph == m_over.Old()) return Log("the graph before does not come back from a call: the running one's pictures show at once");
    if (graph != m_core) return Log("a graph beside the running one does not come back from a call: the film keeps the running one's pictures");
    Again("a call of it did not come back");
}
// the running graph is out of reach: nothing is to be waited for any more, since it is not taken again in this film, or the call has been away for so long that nobody can say
bool CoreHost::Gone() { std::string why; return m_stood.Out(m_name, 0, pm::BoundedCore::kName, why) || pm::BoundedCore::StandsMs(m_core) > pm::step::kGoneMs; }
// the old graph hands out nothing more: it goes, and the picture it was to show last is the running one's too
void CoreHost::OldStands()
{
    PushCore* stood = nullptr;
    m_over.Retire(*m_api, m_core, [&](PushCore* old) { stood = old; }, [](const std::string& line) { Log(line); });
    if (!stood) return;
    m_over.ForgetDrop(); m_srv.clear(); CloseAsync(stood, "the graph that stood");
}
// the core failed in this film: is it taken once more?
void CoreHost::Again(const std::string& why)
{
    std::string out; m_stood.Note(m_name, 0, pm::BoundedCore::kName, why);
    Log(m_stood.Out(m_name, 0, pm::BoundedCore::kName, out) ? "the film goes on without pushcore: " + out : "the film goes on without pushcore until the call is back (" + why + ")");
    pm::live::Facts off; off.off = pm::live::kLeft; m_live.Say(off);
}
static constexpr int64_t kPerUs = 10;   // a picture's time counts 100 ns
// ... and it did not open again at the picture pts: the film's own pictures go on, as they did while the call was away
void CoreHost::NotAgain(const std::string& why, int64_t pts)
{
    std::string out; m_stood.NotOpened(m_name, 0, pm::BoundedCore::kName, why, pts / kPerUs);
    Log(m_stood.Out(m_name, 0, pm::BoundedCore::kName, out) ? "the film goes on without pushcore: " + out : std::format("the film goes on without pushcore for the next {} s of it ({})", m_stood.kAgainUs / 1000000, why));
}
bool CoreHost::Caps(PushCoreCaps& c)
{
    c = pmSized<PushCoreCaps>();
    return m_api && SehCaps(m_api, 0, m_paths.runtimeDir.c_str(), &c) == PUSHCORE_OK;
}

// ------------------------------------------------------------------------------------------------ device
bool CoreHost::EnsureDevice(uint64_t luid, AdapterPick pick, std::string& err)
{
    if (m_dev) return true;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    HRESULT hr = E_FAIL;
    if (pick != AdapterPick::Warp) {
        ComPtr<IDXGIFactory4> f;
        ComPtr<IDXGIAdapter1> ad;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
            if (luid) { LUID l; l.LowPart = DWORD(luid & 0xFFFFFFFFu); l.HighPart = LONG(luid >> 32); f->EnumAdapterByLuid(l, IID_PPV_ARGS(&ad)); }
            if (!ad) { ComPtr<IDXGIFactory6> f6; if (SUCCEEDED(f.As(&f6))) f6->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&ad)); }
        }
        if (ad) {
            hr = D3D11CreateDevice(ad.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, UINT(std::size(levels)), D3D11_SDK_VERSION, &dev, nullptr, &ctx);
            if (SUCCEEDED(hr)) { const pm::GpuAdapter a = pm::GpuAdapterOf(ad.Get()); m_deviceName = Narrow(a.name); m_driver = pm::DriverText(a.driver); m_luid = a.luid; m_vendor = a.vendor; }
        }
    }
    if (FAILED(hr)) {
        if (pick != AdapterPick::Warp) Log(std::format("no hardware D3D11 device (0x{:08X}): WARP", uint32_t(hr)));
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags & ~D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels, UINT(std::size(levels)), D3D11_SDK_VERSION, &dev, nullptr, &ctx);
        if (FAILED(hr)) { err = std::format("D3D11CreateDevice failed (0x{:08X})", uint32_t(hr)); return false; }
        m_warp = true; m_deviceName = "WARP"; m_driver.clear(); m_luid = 0;
    }
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
    ctx.As(&m_ctx4);
    m_dev = dev; m_ctx = ctx;
    Log(std::format("D3D11 device on {} (LUID {:016X}, feature level 0x{:X}){}", m_deviceName, m_luid, uint32_t(dev->GetFeatureLevel()), m_ctx4 ? "" : ", no ID3D11DeviceContext4 (fences unusable)"));
    return true;
}
bool CoreHost::AdoptDevice(ID3D11Device* dev, HANDLE mutex, std::string& err)
{
    if (!dev) { err = "no D3D11 device"; return false; }
    if (m_dev.Get() == dev) { m_player.SetMutex(mutex); return true; }
    CloseCore();   // the core, the ingress ring and the egress objects belong to the old device
    m_up.clear(); m_upW = m_upH = 0;
    m_stage.Reset(); m_stageFmt = DXGI_FORMAT_UNKNOWN; m_stageW = m_stageH = 0;
    m_cs.Reset(); m_cb.Reset();
    for (int i = 0; i < 3; ++i) { m_plane[i].Reset(); m_planeStage[i].Reset(); m_uav[i].Reset(); }
    m_planeW = m_planeH = 0;
    ComPtr<ID3D11DeviceContext> ctx;
    dev->GetImmediateContext(&ctx);
    ComPtr<ID3D10Multithread> mt;   // pushcore records on the immediate context from its own threads
    if (SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
    m_ctx4.Reset();
    ctx.As(&m_ctx4);
    m_dev = dev; m_ctx = ctx; m_player.SetMutex(mutex);
    m_warp = false; m_luid = 0; m_deviceName = "the player's device";
    pm::GpuAdapter ad;   // the adapter of the player's device (one read: the quick start reads its vendor)
    if (pm::AdapterOfDevice(dev, ad)) { m_deviceName = Narrow(ad.name); m_luid = ad.luid; m_warp = ad.vendor == 0x1414 && ad.device == 0x8c; }
    m_vendor = ad.vendor; m_driver = pm::DriverText(ad.driver);
    Log(std::format("D3D11 device adopted: {} (LUID {:016X}){}", m_deviceName, m_luid, m_ctx4 ? "" : ", no ID3D11DeviceContext4 (fences unusable)"));
    return true;
}

// ------------------------------------------------------------------------------------------------ acquire / release
void CoreHost::ReturnFrom(PushCore* core)
{
    if (!core) return;
    PushCoreFrame fr[16]; uint32_t n = 0; int dropped = 0;
    while (m_api->poll(core, fr, sizeof fr[0], 16, &n, 0) == PUSHCORE_OK && n) { for (uint32_t i = 0; i < n; i++) m_api->presented(core, fr[i].lease, nullptr); dropped += int(n); n = 0; }
    if (dropped) Log(std::format("returned {} undelivered pushcore frames", dropped));
}
void CoreHost::ReturnAll(const char* why)
{
    if (m_over.Old()) { ReturnFrom(m_over.Old()); RetireOld(why); }
    ReturnFrom(m_core);
}
void CoreHost::CloseCore()
{
    DropNext();
    if (PushCore* const old = m_over.TakeOld()) { ReturnFrom(old); CloseAsync(old, "the old graph"); }
    CloseRetired();
    m_over.ForgetDrop();
    if (!m_core) return;
    ReturnFrom(m_core);
    pm::SehCloseGraph(m_api, m_core, &m_player);
    m_core = nullptr; m_film.Graph(pm::Mono100ns());   // the next core may lie at the same address
    m_srv.clear();
}

// ------------------------------------------------------------------------------------------------ fast start, and a change while pictures play
// a core closed on its own thread (a close waits for any graph build in the process)
void CoreHost::CloseAsync(PushCore* core, std::string what)
{
    if (!core) return;
    const PushCoreApi* api = m_api;
    std::thread([this, api, core, what = std::move(what)] { const uint64_t t0 = GetTickCount64(); pm::SehCloseGraph(api, core, &m_player); Log(std::format("{} closed in {} ms (own thread)", what, GetTickCount64() - t0)); }).detach();
}
void CoreHost::RetireOld(const char* why)
{
    const bool quick = m_over.OldIs(pm::ChangeOver::Kind::FastStart);
    m_over.Retire(*m_api, m_core, [&](PushCore* old) {
        CloseRetired();
        m_retired = old; m_srv.clear();
        Log(std::format("{} retired ({}), {} ms after the one that took over began to open; it closes at the next seek or end", quick ? "quick start: the quick graph" : "the old graph", why, GetTickCount64() - m_overTick));
    }, [](const std::string& line) { Log(line); });
}
// the graph that is to take over is not wanted any more: closed now, or by its thread when it is open
void CoreHost::DropNext()
{
    const bool change = m_over.Expects(pm::ChangeOver::Kind::Change);
    m_over.GiveUp([&](PushCore* c) { CloseAsync(c, change ? "the new graph (not taken over)" : "the full graph (not taken over)"); });
    m_want = {}; m_last = {};
}
// as the filter's QuickStartWanted: NVIDIA, frame generation that starts without NGX, an NGX stage in the full graph,
// no RTX Video HDR, and no full graph opened before in this process (its NGX core is warm then)
bool CoreHost::QuickWanted(const PushCoreSettings& ps, std::string& why)
{
    wchar_t v[8] = {};
    if (pm_env_w(L"PUSHMPC_FILTER_QuickStart", v, 8) && v[0] == L'0') { why = "switched off (QuickStart 0)"; return false; }
    // PUSHMPC_TEST_QUICK_ANY_GPU=1 (tests only: the stub core on WARP): no GPU and no warm-core condition
    wchar_t anyGpu[8] = {};
    const bool test = pm_env_w(L"PUSHMPC_TEST_QUICK_ANY_GPU", anyGpu, 8) && anyGpu[0] == L'1';
    if (!test && (m_warp || !m_dev || m_vendor != 0x10DE)) { why = "not an NVIDIA GPU"; return false; }
    if (ps.multiplier < 2) { why = "no frame generation"; return false; }
    if (ps.fgBackend != PUSHCORE_FG_VFG && ps.fgBackend != PUSHCORE_FG_NVOF && ps.fgBackend != PUSHCORE_FG_FSR) { why = "the frame generation method needs NGX"; return false; }
    if (ps.videoHdr) { why = "RTX Video HDR sets the output signal"; return false; }
    if (!((ps.sr && ps.srMethod == PUSHCORE_SR_METHOD_RTX) || ps.nr)) { why = "no NGX stage: the full graph opens fast"; return false; }
    if (m_fullOpened && !test) { why = "a full graph opened before in this process: its NGX core is warm"; return false; }
    return true;
}
// what the log calls a graph that is to take over
struct Named { const char *what, *graph; };
static Named NameOf(pm::ChangeOver::Kind k)
{
    using Kind = pm::ChangeOver::Kind;
    return k == Kind::Change ? Named{ "a change", "the new graph" } : k == Kind::Return ? Named{ "the call is back", "the same graph again" } : Named{ "quick start", "the full graph" };
}
// the graph that is to take over, beside the running one (platform/core/graph_open.h); handed to Submit through m_over
void CoreHost::OpenBeside(pm::ChangeOver::Kind kind, pm::ChangeOver::Same same, const PushCoreSettings& ps)
{
    const Named name = NameOf(kind);
    m_overTick = GetTickCount64();
    pm::OpenNext(m_over, kind, same, m_open, ps, [this, name](PushCore* c) { CloseAsync(c, std::string(name.graph) + " (no longer wanted)"); },
        [this, name](const pm::BesideEnd& e) {   // the host is never destroyed
            if (!e.tried) return;
            Log(std::format("{}: {} {} in {:.0f} ms{}", name.what, name.graph, e.opened ? "opened" : "did not open", e.ms, e.err.empty() ? "" : ": " + e.err));
            if (e.kept && e.opened) m_fullOpened = true;
        });
}
// after a submit of source frame pts into the running graph (m_lock held)
void CoreHost::Submitted(ID3D11Texture2D* tex, uint32_t slice, int64_t pts)
{
    Handover(tex, slice, pts);
    if (!m_last.wanted) return;
    D3D11_TEXTURE2D_DESC d = {};
    tex->GetDesc(&d);
    d.MipLevels = d.ArraySize = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = d.MiscFlags = 0;
    if (FAILED(m_dev->CreateTexture2D(&d, nullptr, &m_last.picture))) { m_last = {}; return Changed("has no place for the last picture"); }
    { const auto mine = Mine(); m_ctx->CopySubresourceRegion(m_last.picture.Get(), 0, 0, 0, 0, tex, slice, nullptr); }
    m_last.pts = pts; m_last.tick = GetTickCount64();
    if (m_api->drain) (void)m_api->drain(m_core, 1);
}
// the graph that is expected gets the same frame as its first one (its own
// output for it is dropped); the running one delivers up to and including it
void CoreHost::Handover(ID3D11Texture2D* tex, uint32_t slice, int64_t pts)
{
    using Over = pm::ChangeOver;
    const bool change = m_over.Expects(Over::Kind::Change), quick = m_over.Expects(Over::Kind::FastStart);
    const Named name = NameOf(change ? Over::Kind::Change : quick ? Over::Kind::FastStart : Over::Kind::Return);
    const bool gone = !Answers();
    if ((!quick || gone) && m_over.Opening() && GetTickCount64() - m_overTick > pm::kOpenBoundMs) {
        m_over.GiveUp([&](PushCore* c) { CloseAsync(c, std::string(name.graph) + " (late)"); });
        return change ? Refused("did not open within the bound", true) : NotAgain("it did not open again in time", pts);
    }
    auto t = pmSized<PushCoreSubmitTiming>();
    t.streamNow100ns = INT64_MIN;
    const Over::Taken took = m_over.AtSubmit(*m_api, m_core, m_out, tex, slice, pts, t, [](PushCoreSubmitTiming&) {},
                                             [&, stood = gone ? m_core : nullptr](PushCore* c) { CloseAsync(c, c == stood ? "the graph that stood" : std::string(name.graph) + " (not taken over)"); }, gone);
    if (took.step == Over::Step::Nothing) return;
    if (took.step == Over::Step::Stays) {
        if (change) return Refused(took.why, took.shape);
        if (!Answers()) return NotAgain(std::string(name.graph) + " " + took.why, pts);
        Tell(); Log("quick start: the full graph " + took.why + ": the quick graph stays");
        return;
    }
    if (gone) { m_srv.clear(); m_film.Graph(pm::Mono100ns()); }   // nothing of the one before is asked for any more
    else if (quick && m_api->routeHandover) Log(took.gate == PUSHCORE_OK ? std::string("quick start: the held-frame route's gate goes from the quick graph to the full graph") : std::format("quick start: pushcore_routeHandover -> {}: the full graph measures afresh", took.gate));
    Log(std::format("{} at pts {:.3f} s, {} ms after {}: {} (output {}x{} x{}; before {}x{} x{})", change ? "change over" : quick ? "quick start: handover" : "the film has pushcore again", pts / 1e7, GetTickCount64() - m_overTick,
        change ? "the change was asked for" : quick ? "the quick graph opened" : "it began to open", m_out.description, m_out.width, m_out.height, m_out.multiplier, took.before.width, took.before.height, took.before.multiplier));
    if (change) Changed(""); else Tell();
}
// the new graph does not take over beside the running one: the rule again, with no room for a second one
void CoreHost::Refused(const std::string& why, bool shape)
{
    // nothing opens while a call is away: the running graph stays, or, where it is that one, opens again by itself
    if (!Answers() || pm::EnginesAway::Is(pm::BoundedCore::kName)) return Changed(why, shape);
    if (!shape || pm::WayOf({ .user = m_want.user, .room = false }) != pm::Way::Reopen) return Changed(why, shape);
    Log("a change of the user's: the new graph " + why + ": the running one plays out and the new one opens in its place");
    m_last = { .wanted = true };
}
// the graph that plays out has nothing left, or took too long
bool CoreHost::Drained() const
{
    auto ps = pmSized<PushCoreStats>();
    return (m_api->drain ? m_api->drain(m_core, 1) == PUSHCORE_OK : m_api->stats(m_core, &ps) == PUSHCORE_OK && ps.pendingFrames == 0)
        || GetTickCount64() - m_last.tick > uint64_t(pm::kOpenBoundMs);
}
// the running graph's pictures are out (or a seek dropped them): it closes, the new one opens in its place and gets the kept picture as its first. One
// that does not open, or is not what the player was told: what ran opens again. false: nothing runs any more
bool CoreHost::OpenInPlace(std::string& err)
{
    const auto last = std::exchange(m_last, {});
    const Want want = std::exchange(m_want, {});
    const PushCoreOutputInfo ran = m_out;
    const std::vector<uint8_t> gate = RouteGate();
    const uint64_t t0 = GetTickCount64();
    const auto open = [&](const PushCoreSettings& ps, std::string& why) {
        CloseCore();
        if (!(m_core = m_open(ps, 0, why))) { why = "did not open: " + why; return; }
        m_out = pmSized<PushCoreOutputInfo>();
        m_api->outputInfo(m_core, &m_out);
    };
    std::string why; bool shape = true;
    open(want.ps, why);
    if (m_core && !(why = pm::ChangeOver::Unlike(ran, m_out, want.same)).empty()) shape = false;
    if (!why.empty()) { std::string e; open(m_run.set, e); if (!m_core) err = "the graph that ran " + e; }
    if (m_core) {
        AdoptGate(gate);
        if (last.picture) {
            auto t = pmSized<PushCoreSubmitTiming>();
            t.streamNow100ns = INT64_MIN;
            if (const int r = m_api->submit(m_core, last.picture.Get(), 0, last.pts, PUSHCORE_SUBMIT_DISCONTINUITY, &t); r == PUSHCORE_OK) m_over.StartsAt(last.pts);
            else { m_gap = true; Log(std::format("a change: the last picture again -> {} {}", r, m_api->lastError(m_core))); }
        }
        Log(std::format("a change: opened in the running graph's place in {} ms: {}", GetTickCount64() - t0, m_out.description));
    }
    m_want = want;
    Changed(why, shape);
    return m_core != nullptr;
}
// how a change ended: "" = its settings run from here (what the key, the app and the owner know); else why not, and the running graph plays on
void CoreHost::Changed(const std::string& why, bool shape)
{
    const Want w = std::exchange(m_want, {});
    if (why.empty()) { SettingsOf(m_key, w.ps); m_run.set = w.ps; Tell(); }
    else Log("a change: the new graph " + why + (Answers() ? ": the running one plays on" : ""));
    if (w.ended) w.ended(why, shape);
}
// other settings while pictures play (m_lock held): nothing stops and no picture inside is lost. On the running graph where it takes them, else by a
// graph beside it that takes over at a submit. ended(""): they run from now on, ended(why): they do not; maybe before this returns. Not while Changing()
void CoreHost::ChangeTo(const PushCoreSettings& ps, pm::ChangeOver::Same same, bool user, Ended ended, pm::Extent to)
{
    m_want = { ps, same, user, std::move(ended) };
    if (!Answers()) return Changed("is not opened: pushcore does not answer");
    if (m_api->setSettings(m_core, &ps) == PUSHCORE_OK && m_api->applySettings(m_core) == PUSHCORE_OK) {
        m_api->outputInfo(m_core, &m_out);
        Log("a change: the running graph took it live: " + std::string(m_out.description));
        return Changed("");
    }
    m_api->setSettings(m_core, &m_run.set);
    PushCoreOutputInfo like = m_out;
    if (to.w && to.h) like.width = to.w, like.height = to.h;
    const pm::GraphRoom room = pm::RoomBeside(m_open, like, ps.multiplier, m_retired);
    if (room.freeIdle) CloseRetired();
    if (pm::WayOf({ .user = user, .room = room.fits }) == pm::Way::Beside) OpenBeside(pm::ChangeOver::Kind::Change, same, ps);
    else Refused("has no room (" + room.Line() + ")", true);
}
// the held-frame route's gate of the running graph, for the one that opens in its place (one core alive at a time)
std::vector<uint8_t> CoreHost::RouteGate() const
{
    uint8_t b[PUSHCORE_ROUTE_STATE_MAX]; uint32_t n = 0;
    return m_core && m_api->routeState && m_api->routeState(m_core, b, sizeof(b), &n) == PUSHCORE_OK ? std::vector<uint8_t>(b, b + n) : std::vector<uint8_t>();
}
void CoreHost::AdoptGate(const std::vector<uint8_t>& gate)
{
    if (gate.empty() || !m_api->routeAdopt) return;
    const int ar = m_api->routeAdopt(m_core, gate.data(), uint32_t(gate.size()));
    Log(ar == PUSHCORE_OK ? "the route's gate of the core before (the same file) handed to the reopened core" : std::format("pushcore_routeAdopt -> {}: the reopened core measures afresh", ar));
}
void CoreHost::SettingsOf(CoreKey& key, const PushCoreSettings& ps)
{
    const auto bytes = [](const PushCoreSettings& x) { const auto* p = reinterpret_cast<const uint8_t*>(&x); return std::vector<uint8_t>(p, p + sizeof(x)); };
    key.settings = bytes(ps); key.graph = bytes(pm::GraphPart(ps));   // the graph's part: the settings minus the live-only class
}
// what plays, for the app; not while the quick graph runs: it is on its way out, and no choice of Auto's
void CoreHost::Tell(const PushCoreStats* read)
{
    if (Quick()) return;
    PushCoreStats st;
    if (!read && !Stats(st)) return;
    if (m_screens) m_live.Screen(m_screens->Film());
    m_live.Say(pm::live::CoreFacts(read ? *read : st, m_out, m_run.set, m_out.multiplier ? m_out.multiplier : m_run.set.multiplier, m_run.w, m_run.h, m_run.fps, m_run.hdr, m_run.gpu), std::exchange(why, pm::OsdWhy::None));
}
uint64_t CoreHost::Acquire(const CoreKey& keyIn, const PushCoreStreamInfo& si, const PushCoreSettings& psIn, Reuse& how, double& ms, std::string& err)
{
    m_screens = pm::hdr::ScreenHost::Open(Log, true);
    pm::VrrAtPlayerStart(Log);
    PushCoreSettings ps = psIn;
    CoreKey key = keyIn;
    SettingsOf(key, psIn);
    const uint64_t t0 = GetTickCount64();
    if (m_owner) Log("a new script instance takes the core over from the previous one (mpv reload)");
    m_owner = 0;
    if (m_over.Expects(pm::ChangeOver::Kind::Change) || m_last.wanted) DropNext();   // the last instance's
    m_gap = false;
    how = DecideReuse(m_core != nullptr, m_key, key);
    // fast start: the quick graph cannot take other settings (a reload there would start NGX inline): open again
    if ((how == Reuse::Reload || how == Reuse::Live) && Quick()) how = Reuse::Reopen;
    if (how == Reuse::Flush || how == Reuse::Live || how == Reuse::Reload) {
        ReturnAll("a new instance"); CloseRetired(); m_over.ForgetDrop();
        int r = m_api->flush(m_core);
        if (r == PUSHCORE_OK && how != Reuse::Flush) {   // HDRC-2d6: Live = setSettings alone (pushcore takes the live-only class there)
            r = m_api->setSettings(m_core, &ps);
            if (r == PUSHCORE_OK && how == Reuse::Reload) r = m_api->reload(m_core);
        }
        if (r != PUSHCORE_OK) { Log(std::format("{} failed ({} {}): reopening", ReuseName(how), r, m_api->lastError(m_core))); how = Reuse::Reopen; }
    }
    // round 8b: a new file (another file number than the last instance's): a reused core's route gate starts from zero;
    // the same file reopened (the quick graph with other settings, a failed reload) keeps it, one core alive at a time
    const bool newFile = m_file >= 0 && m_fileSeen && m_file != m_lastFile;
    m_lastFile = m_file; m_fileSeen = true;
    if (m_core && how != Reuse::Reopen && newFile && m_api->routeReset) { m_api->routeReset(m_core); Log("a new file: the route's gate starts from zero"); }
    std::vector<uint8_t> gate;
    if (how == Reuse::Reopen && m_key.SameStream(key) && !newFile) gate = RouteGate();
    if (how == Reuse::Reopen) CloseCore();
    m_open = { m_api, m_dev, si, m_paths.runtimeDir, m_paths.shaderDir, m_paths.logFile, &Log, &m_player };
    if (!m_core) {
        std::string qwhy, oerr;
        if (QuickWanted(ps, qwhy)) {
            // the quick graph: NVIDIA Image Scaling (round 10, the user's "Use NIS", as the filter; the driver's RTX VSR
            // through D3D11 only with PUSHMPC_FILTER_QuickVsr=1, for A/B runs) and no AI clean-up;
            // everything else as the full graph
            PushCoreSettings qs = ps;
            qs.srMethod = PUSHCORE_SR_METHOD_NIS; qs.nr = 0;
            wchar_t qv[8] = {};
            const bool quickVsr = pm_env_w(L"PUSHMPC_FILTER_QuickVsr", qv, 8) && qv[0] == L'1';
            // round 8 ("Wait for the full setup."): the held-frame route waits for the full graph (Handover)
            m_core = m_open(qs, PUSHCORE_FLAG_NO_WARM_CACHE | (quickVsr ? PUSHCORE_FLAG_QUICK_VSR : 0u) | (m_api->routeHandover ? PUSHCORE_FLAG_QUICK_GRAPH : 0u), oerr);
            if (m_core) {
                auto qst = pmSized<PushCoreStats>();
                const bool vsr = quickVsr && m_api->stats(m_core, &qst) == PUSHCORE_OK && qst.quickVsr;
                Log(std::format("quick start: quick graph open in {} ms ({}); the full graph follows", GetTickCount64() - t0,
                    vsr ? "the driver's RTX VSR through the D3D11 video processor" : "NVIDIA Image Scaling"));
                OpenBeside(pm::ChangeOver::Kind::FastStart, {}, ps);
            } else Log("quick start: the quick graph did not open (" + oerr + "): the full graph opens now");
        } else Log("quick start: not used (" + qwhy + ")");
        if (!m_core) {
            m_core = m_open(ps, 0, oerr);
            if (m_core) m_fullOpened = true;
        }
        if (!m_core) { m_title.reset(); err = oerr; ms = double(GetTickCount64() - t0); return 0; }
        // round 8b: the gate of the core closed above for this same file, before the new core's first frame
        AdoptGate(gate);
    }
    m_film.Graph(pm::Mono100ns());
    m_out = pmSized<PushCoreOutputInfo>();
    m_api->outputInfo(m_core, &m_out);
    m_key = key;
    m_owner = m_nextToken++;   // who holds it lets the title go (Release)
    if (m_screens)   // the hosts hand over the transfer alone: an HDR10+ or Dolby Vision title counts as HDR10, whose route is the same (tier.h)
        m_screens->Playing(m_title, pm::hdr::TitleOf(si.transfer == 16, si.transfer == 18, false, false), ProcessPlayerWindow);
    m_run = { si.width, si.height, si.fpsNum > 0 && si.fpsDen > 0 ? double(si.fpsNum) / si.fpsDen : 0.0, pushmpc::content::IsHdrTransfer(int(si.transfer)), ps, {} };
    if (pm::GpuAdapter ad; pm::AdapterOfDevice(m_dev.Get(), ad)) m_run.gpu.family = ad.family;
    m_run.gpu.stages = pm::CoreStages(Number());
    Tell();
    ms = double(GetTickCount64() - t0);
    return m_owner.load();
}
static void SayCosts(const std::string& t) { Log(t); }
void CoreHost::Release(uint64_t token)
{
    if (!Owns(token)) return;
    if (m_over.Expects(pm::ChangeOver::Kind::Change) || m_last.wanted) DropNext();   // a change of this instance's; a fast start goes on for the next one
    if (const std::string costs = m_api ? pm::CoreAccount::Text(*m_api, m_core) : std::string(); !costs.empty()) Log(costs);
    m_film.Close(SayCosts);
    ReturnAll("the instance ends");
    CloseRetired();
    m_owner = 0; m_title.reset(); m_live.Stop();
    keeps = false; source = nullptr; alloc = nullptr; release = nullptr; tag = nullptr; sourceTex = nullptr; rawOut = nullptr; grid = nullptr; handW = handH = 0;
}
bool CoreHost::Stats(PushCoreStats& st)
{
    st = pmSized<PushCoreStats>();
    return m_core && m_api->stats(m_core, &st) == PUSHCORE_OK;
}
pm::Costs CoreHost::CostsOf(const pm::Gpu& g) const { return pm::CoreFilm::Stored(pm::Costs(pm::FirstCostsOf(g.name, g.family)), { pm::learned::CardOf(g.name), m_driver }, SayCosts); }
void CoreHost::Film(const pm::Costs& c, const pm::Gpu& g, const std::string& name) { m_film.Open(c, { pm::learned::CardOf(g.name), m_driver }, name, SayCosts); m_grainKept.Film(name); m_name = name; }
void CoreHost::CatchUp(uint64_t token) { if (Owns(token)) m_film.CatchUp(SayCosts); }
void CoreHost::SaveCosts() { m_film.Save(SayCosts); }
bool CoreHost::EachSecond(pm::Gpu& g, const pm::Source& film, const pm::Display& d, const pm::Choice& c, const std::string& preset)
{
    using Say = pm::step::LostUpscalers::Say;
    constexpr uint64_t kTickMs = 1000;   // the filter's Auto tick, as mpv's kRoutePollMs
    const uint64_t now = NowMs();
    if (!Takes() || now - m_lostTick < kTickMs) return false;   // the quick start's graph is on its way out
    m_lostTick = now;
    PushCoreStats st; const bool ok = Stats(st);
    if (ok) {
        Tell(&st);
        const int64_t at = pm::Mono100ns();
        pm::CoreFilm::Runs r; static_cast<PushCoreSettings&>(r.set) = m_run.set; r.set.plan = pm::PlanOf(c); r.preset = preset; r.core = g.core; r.w = m_out.width; r.h = m_out.height; r.film = film; r.display = d; r.Plan(c); r.Core(st);
        m_film.Read(*m_api, m_core, at);
        m_film.Tick(r, at, SayCosts);
    }
    if (m_grainKept.Take(st, ok, c)) Log(m_grainKept.Line());
    const Say say = m_lost.Take(st, ok);
    if (say != Say::Nothing) Log(pm::step::LostUpscalers::Line(say));
    if (say == Say::Replace) m_lost.Strike(g);
    return say == Say::Replace;
}

// ------------------------------------------------------------------------------------------------ ingress
bool CoreHost::EnsureUpload(uint32_t w, uint32_t h, bool p010, std::string& err)
{
    if (!m_up.empty() && m_upW == w && m_upH == h && m_upP010 == p010) return true;
    m_up.clear(); m_upNext = 0;
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1;
    d.Format = p010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    for (int i = 0; i < 4; ++i) {
        Up u;
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        HRESULT hr = m_dev->CreateTexture2D(&d, nullptr, &u.staging);
        if (SUCCEEDED(hr)) { d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = 0; hr = m_dev->CreateTexture2D(&d, nullptr, &u.tex); }
        if (FAILED(hr)) { err = std::format("cannot create the {} upload textures {}x{} (0x{:08X})", p010 ? "P010" : "NV12", w, h, uint32_t(hr)); m_up.clear(); return false; }
        m_up.push_back(u);
    }
    m_upW = w; m_upH = h; m_upP010 = p010;
    return true;
}
bool CoreHost::CanSubmit() { return m_core && !m_last.picture && m_api->canSubmit(m_core) != 0; }
bool CoreHost::Took(int r, std::string& err)
{
    m_full = r == PUSHCORE_BUSY;
    if (r == PUSHCORE_OK) m_gap = false;
    else err = m_full ? std::string("pushcore is busy: what it has finished waits to be fetched") : std::format("pushcore submit -> {} {}", r, m_api->lastError(m_core));
    return r == PUSHCORE_OK;
}
// a source picture into the running graph; where that one is out of reach, into the one that opens in its place, once it is there
bool CoreHost::Give(ID3D11Texture2D* tex, uint32_t slice, int64_t pts, bool discontinuity, PushCoreSubmitTiming& t, std::string& err)
{
    if (!Answers()) {
        std::string out;
        if (m_over.Expects()) { Handover(tex, slice, pts); if (Answers()) { m_gap = false; return m_alone = true; } }
        else if (!pm::EnginesAway::Is(pm::BoundedCore::kName) && !m_stood.Out(m_name, 0, pm::BoundedCore::kName, out) && !m_stood.Rests(m_name, 0, pm::BoundedCore::kName, pts / kPerUs)) OpenBeside(pm::ChangeOver::Kind::Return, { .size = true, .count = true }, m_run.set);
    }
    if (!Took(m_api->submit(m_core, tex, slice, pts, discontinuity ? PUSHCORE_SUBMIT_DISCONTINUITY : 0u, &t), err)) return false;
    Submitted(tex, slice, pts);
    return true;
}
bool CoreHost::Submit(int64_t s, int64_t pts, bool discontinuity, std::string& err)
{
    if (!Answers() && m_last.wanted) { m_last = {}; Changed("cannot open in the place of a graph that does not answer"); }
    m_full = false;
    if (!Settle(err)) return false;
    if (m_last.picture) return m_alone = m_gap = true;          // the running graph plays out: a caller that cannot wait shows this picture as decoded
    if (!m_core) { err = "no graph runs"; return false; }
    m_alone = m_gap; discontinuity |= m_gap;   // until a picture is taken: a refused one comes again
    auto t = pmSized<PushCoreSubmitTiming>();         // no Dolby Vision block
    t.pairMultiplier = !grid ? pairK : s > 0 ? uint32_t(grid->K(s - 1)) : 0;
    t.streamNow100ns = INT64_MIN;                     // no presentation clock: always the full group
    if (sourceTex) {   // zero copy: the player's own texture (pushcore copies it into its ingress ring)
        ID3D11Texture2D* tex = nullptr; uint32_t slice = 0;
        if (!sourceTex(s, tex, slice) || !tex) { err = std::format("source texture {} is not available", s); return false; }
        return Give(tex, slice, pts, discontinuity, t, err);
    }
    PlaneView v;
    if (!source || !source(s, v)) { err = std::format("source frame {} is not available", s); return false; }
    const bool p010 = v.bits > 8;
    if (!EnsureUpload(v.width, v.height, p010, err)) return false;
    const int64_t began = pm::Mono100ns();
    Up& u = m_up[m_upNext]; m_upNext = (m_upNext + 1) % m_up.size();
    D3D11_MAPPED_SUBRESOURCE m = {};
    HRESULT hr = m_ctx->Map(u.staging.Get(), 0, D3D11_MAP_WRITE, 0, &m);
    if (FAILED(hr)) { err = std::format("Map(upload) failed (0x{:08X})", uint32_t(hr)); return false; }
    uint8_t* y = static_cast<uint8_t*>(m.pData);
    uint8_t* uv = y + size_t(m.RowPitch) * v.height;   // NV12 / P010: the chroma plane follows the luma rows
    const uint32_t cw = v.width / 2, ch = v.height / 2;
    if (!p010) {
        for (uint32_t r = 0; r < v.height; ++r) memcpy(y + size_t(r) * m.RowPitch, v.data[0] + r * v.stride[0], v.width);
        for (uint32_t r = 0; r < ch; ++r) {
            const uint8_t* pu = v.data[1] + r * v.stride[1]; const uint8_t* pv = v.data[2] + r * v.stride[2];
            uint8_t* o = uv + size_t(r) * m.RowPitch;
            for (uint32_t x = 0; x < cw; ++x) { o[2 * x] = pu[x]; o[2 * x + 1] = pv[x]; }
        }
    } else {
        const int shift = 16 - std::clamp(v.bits, 9, 16);   // P010 keeps the sample in the high bits
        for (uint32_t r = 0; r < v.height; ++r) {
            const uint16_t* pi = reinterpret_cast<const uint16_t*>(v.data[0] + r * v.stride[0]);
            uint16_t* o = reinterpret_cast<uint16_t*>(y + size_t(r) * m.RowPitch);
            for (uint32_t x = 0; x < v.width; ++x) o[x] = uint16_t(pi[x] << shift);
        }
        for (uint32_t r = 0; r < ch; ++r) {
            const uint16_t* pu = reinterpret_cast<const uint16_t*>(v.data[1] + r * v.stride[1]);
            const uint16_t* pv = reinterpret_cast<const uint16_t*>(v.data[2] + r * v.stride[2]);
            uint16_t* o = reinterpret_cast<uint16_t*>(uv + size_t(r) * m.RowPitch);
            for (uint32_t x = 0; x < cw; ++x) { o[2 * x] = uint16_t(pu[x] << shift); o[2 * x + 1] = uint16_t(pv[x] << shift); }
        }
    }
    m_ctx->Unmap(u.staging.Get(), 0);
    m_ctx->CopyResource(u.tex.Get(), u.staging.Get());
    Notes()->Work(pm::measure::element::Ingress, double(pm::Mono100ns() - began) / 1e4);
    return Give(u.tex.Get(), 0, pts, discontinuity, t, err);
}
bool CoreHost::Flush(std::string& err)
{
    ReturnAll("a seek"); CloseRetired();   // a quiet moment
    m_live.Seek();
    m_over.ForgetDrop();
    if (m_last.wanted) { m_last.picture.Reset(); if (!OpenInPlace(err)) return false; }
    const int r = m_api->flush(m_core);
    if (r != PUSHCORE_OK) { err = std::format("pushcore_flush -> {} {}", r, m_api->lastError(m_core)); return false; }
    return true;
}

// ------------------------------------------------------------------------------------------------ egress
static const char kCs[] = R"(
Texture2D<float4> src : register(t0);
RWTexture2D<uint> outY : register(u0);
RWTexture2D<uint> outU : register(u1);
RWTexture2D<uint> outV : register(u2);
cbuffer C : register(b0) { float kr; float kb; float black; float luma; float mid; float chroma; float maxCode; uint w; uint h; uint sw; uint sh; };
)" PM_FIT_HLSL R"([numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x * 2 >= w || id.y * 2 >= h) return;
    const float kg = 1.0 - kr - kb;
    float cb = 0, cr = 0;
    [unroll] for (uint j = 0; j < 2; ++j) [unroll] for (uint i = 0; i < 2; ++i) {
        const uint2 p = min(id.xy * 2 + uint2(i, j), uint2(w - 1, h - 1));
        const float3 c = Fit(p);
        const float y = kr * c.r + kg * c.g + kb * c.b;
        outY[p] = (uint)clamp(round(black + luma * y), 0, maxCode);
        cb += (c.b - y) / (2.0 * (1.0 - kb));
        cr += (c.r - y) / (2.0 * (1.0 - kr));
    }
    outU[id.xy] = (uint)clamp(round(mid + chroma * cb * 0.25), 0, maxCode);
    outV[id.xy] = (uint)clamp(round(mid + chroma * cr * 0.25), 0, maxCode);
}
)";
struct EgressNumbers { float kr, kb, black, luma, mid, chroma, maxCode; uint32_t w, h, sw, sh, unused; };   // the shader's C
bool CoreHost::ConfigureEgress(OutFmt fmt, const pm::YuvColour& as, std::string& err)
{
    m_fmt = fmt; m_as = as;
    if (!OutIs420(fmt) || m_cs) return true;
    ComPtr<ID3DBlob> code, errs;
    HRESULT hr = D3DCompile(kCs, sizeof(kCs) - 1, "pushmpc_420", nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errs);
    if (FAILED(hr)) { err = "4:2:0 shader: " + std::string(errs ? static_cast<const char*>(errs->GetBufferPointer()) : "D3DCompile failed"); return false; }
    hr = m_dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &m_cs);
    if (SUCCEEDED(hr)) { D3D11_BUFFER_DESC b = { sizeof(EgressNumbers), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 }; hr = m_dev->CreateBuffer(&b, nullptr, &m_cb); }
    if (FAILED(hr)) { err = std::format("4:2:0 shader objects (0x{:08X})", uint32_t(hr)); m_cs.Reset(); return false; }
    return true;
}
bool CoreHost::EnsureStaging(DXGI_FORMAT fmt, uint32_t w, uint32_t h, std::string& err)
{
    if (!OutIs420(m_fmt)) {
        if (m_stage && m_stageFmt == fmt && m_stageW == w && m_stageH == h) return true;
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1; d.Format = fmt;
        d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        m_stage.Reset();
        const HRESULT hr = m_dev->CreateTexture2D(&d, nullptr, &m_stage);
        if (FAILED(hr)) { err = std::format("readback texture {}x{} format {} (0x{:08X})", w, h, uint32_t(fmt), uint32_t(hr)); return false; }
        m_stageFmt = fmt; m_stageW = w; m_stageH = h;
        return true;
    }
    if (m_plane[0] && m_planeW == w && m_planeH == h) return true;
    for (int i = 0; i < 3; ++i) {
        const uint32_t pw = i ? w / 2 : w, ph = i ? h / 2 : h;
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = pw; d.Height = ph; d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1; d.Format = DXGI_FORMAT_R16_UINT;
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        m_plane[i].Reset(); m_uav[i].Reset(); m_planeStage[i].Reset();
        HRESULT hr = m_dev->CreateTexture2D(&d, nullptr, &m_plane[i]);
        if (SUCCEEDED(hr)) hr = m_dev->CreateUnorderedAccessView(m_plane[i].Get(), nullptr, &m_uav[i]);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(hr)) hr = m_dev->CreateTexture2D(&d, nullptr, &m_planeStage[i]);
        if (FAILED(hr)) { err = std::format("4:2:0 plane textures {}x{} (0x{:08X})", pw, ph, uint32_t(hr)); m_plane[0].Reset(); return false; }
    }
    m_planeW = w; m_planeH = h;
    return true;
}
static DXGI_FORMAT Typed(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_UNORM;
    default: return f;
    }
}
bool CoreHost::Readback(PushCore* core, const PushCoreFrame& fr, OutImage& img, std::string& err)
{
    D3D11_TEXTURE2D_DESC td = {};
    fr.texture->GetDesc(&td);
    const uint32_t sw = fr.width ? fr.width : td.Width, sh = fr.height ? fr.height : td.Height, w = handW ? handW : sw, h = handH ? handH : sh;
    if (fr.readyFence) {
        if (!m_ctx4) { m_api->presented(core, fr.lease, nullptr); err = "pushcore hands out fences and this device has no ID3D11DeviceContext4"; return false; }
        m_ctx4->Wait(fr.readyFence, fr.readyValue);
    }
    if (!EnsureStaging(td.Format, handW ? handW : td.Width, handH ? handH : td.Height, err)) { m_api->presented(core, fr.lease, nullptr); return false; }
    if (OutIs420(m_fmt)) {
        auto& srv = m_srv[fr.texture];
        if (!srv) {
            D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
            sd.Format = Typed(td.Format); sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
            const HRESULT hr = m_dev->CreateShaderResourceView(fr.texture, &sd, &srv);
            if (FAILED(hr)) { m_srv.erase(fr.texture); m_api->presented(core, fr.lease, nullptr); err = std::format("the output texture cannot be read by a shader (0x{:08X}): use chroma=444", uint32_t(hr)); return false; }
        }
        const pm::LumaShare share = pm::LumaShareOf(m_as.matrix);
        const pm::YuvCodes codes = pm::CodesOf(m_as.range, m_fmt == OutFmt::Yuv420P10 ? 10 : 8);
        const EgressNumbers cb = { share.r, share.b, codes.black, codes.luma, codes.mid, codes.chroma, codes.most, w, h, sw, sh, 0 };
        m_ctx->UpdateSubresource(m_cb.Get(), 0, nullptr, &cb, 0, 0);
        ID3D11ShaderResourceView* srvs[1] = { srv.Get() };
        ID3D11UnorderedAccessView* uavs[3] = { m_uav[0].Get(), m_uav[1].Get(), m_uav[2].Get() };
        ID3D11Buffer* cbs[1] = { m_cb.Get() };
        m_ctx->CSSetShader(m_cs.Get(), nullptr, 0);
        m_ctx->CSSetShaderResources(0, 1, srvs);
        m_ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
        m_ctx->CSSetConstantBuffers(0, 1, cbs);
        m_ctx->Dispatch((w / 2 + 7) / 8, (h / 2 + 7) / 8, 1);
        ID3D11ShaderResourceView* nullSrv[1] = {}; ID3D11UnorderedAccessView* nullUav[3] = {};
        m_ctx->CSSetShaderResources(0, 1, nullSrv);
        m_ctx->CSSetUnorderedAccessViews(0, 3, nullUav, nullptr);
        for (int i = 0; i < 3; ++i) m_ctx->CopyResource(m_planeStage[i].Get(), m_plane[i].Get());
    } else {
        m_ctx->CopyResource(m_stage.Get(), fr.texture);
    }
    m_api->presented(core, fr.lease, m_ctx.Get());   // the release fence follows the copy on our context
    if (OutIs420(m_fmt)) {
        for (int i = 0; i < 3; ++i) {
            D3D11_MAPPED_SUBRESOURCE m = {};
            const HRESULT hr = m_ctx->Map(m_planeStage[i].Get(), 0, D3D11_MAP_READ, 0, &m);
            if (FAILED(hr)) { err = std::format("Map(4:2:0 plane) failed (0x{:08X})", uint32_t(hr)); return false; }
            const uint32_t pw = i ? w / 2 : w, ph = i ? h / 2 : h;
            for (uint32_t r = 0; r < ph; ++r) {
                const uint16_t* s = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(m.pData) + size_t(r) * m.RowPitch);
                if (m_fmt == OutFmt::Yuv420P10) memcpy(img.data[i] + r * img.stride[i], s, size_t(pw) * 2);
                else { uint8_t* o = img.data[i] + r * img.stride[i]; for (uint32_t x = 0; x < pw; ++x) o[x] = uint8_t(s[x]); }
            }
            m_ctx->Unmap(m_planeStage[i].Get(), 0);
        }
        return true;
    }
    D3D11_MAPPED_SUBRESOURCE m = {};
    const HRESULT hr = m_ctx->Map(m_stage.Get(), 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) { err = std::format("Map(readback) failed (0x{:08X})", uint32_t(hr)); return false; }
    const DXGI_FORMAT f = Typed(td.Format);
    for (uint32_t r = 0; r < h; ++r) {
        const uint8_t* row = static_cast<const uint8_t*>(m.pData) + size_t(r) * m.RowPitch;
        if (f == DXGI_FORMAT_R10G10B10A2_UNORM) {
            const uint32_t* p = reinterpret_cast<const uint32_t*>(row);
            uint16_t* o[3]; for (int i = 0; i < 3; ++i) o[i] = reinterpret_cast<uint16_t*>(img.data[i] + r * img.stride[i]);
            if (m_fmt == OutFmt::Rgb30) for (uint32_t x = 0; x < w; ++x) { const uint32_t v = p[x]; o[0][x] = uint16_t(v & 1023u); o[1][x] = uint16_t((v >> 10) & 1023u); o[2][x] = uint16_t((v >> 20) & 1023u); }
            else { uint8_t* o8[3]; for (int i = 0; i < 3; ++i) o8[i] = img.data[i] + r * img.stride[i];
                   for (uint32_t x = 0; x < w; ++x) { const uint32_t v = p[x]; o8[0][x] = uint8_t((v & 1023u) >> 2); o8[1][x] = uint8_t(((v >> 10) & 1023u) >> 2); o8[2][x] = uint8_t(((v >> 20) & 1023u) >> 2); } }
        } else if (f == DXGI_FORMAT_R8G8B8A8_UNORM || f == DXGI_FORMAT_B8G8R8A8_UNORM || f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
            const bool bgr = f == DXGI_FORMAT_B8G8R8A8_UNORM || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            const int ri = bgr ? 2 : 0, bi = bgr ? 0 : 2;
            if (m_fmt == OutFmt::Rgb24) {
                uint8_t* o[3]; for (int i = 0; i < 3; ++i) o[i] = img.data[i] + r * img.stride[i];
                for (uint32_t x = 0; x < w; ++x) { o[0][x] = row[4 * x + ri]; o[1][x] = row[4 * x + 1]; o[2][x] = row[4 * x + bi]; }
            } else {
                uint16_t* o[3]; for (int i = 0; i < 3; ++i) o[i] = reinterpret_cast<uint16_t*>(img.data[i] + r * img.stride[i]);
                for (uint32_t x = 0; x < w; ++x) { o[0][x] = uint16_t(row[4 * x + ri] << 2); o[1][x] = uint16_t(row[4 * x + 1] << 2); o[2][x] = uint16_t(row[4 * x + bi] << 2); }
            }
        } else { m_ctx->Unmap(m_stage.Get(), 0); err = std::format("unsupported pushcore output format {}", uint32_t(f)); return false; }
    }
    m_ctx->Unmap(m_stage.Get(), 0);
    return true;
}
bool CoreHost::Poll(uint32_t timeoutMs, std::vector<Out<void*>>& out, std::string& err)
{
    PushCoreFrame fr[16]; uint32_t n = 0;
    if (Stands(m_over.Old())) OldStands();
    PushCore* src = m_over.Source(m_core);   // the old graph until its last frame (the real one at the handover)
    (void)m_over.Drain(*m_api);
    int r = m_api->poll(src, fr, sizeof fr[0], 16, &n, src == m_core ? timeoutMs : 0);
    if (Stands(m_over.Old())) { OldStands(); src = m_core; n = 0; r = m_api->poll(src, fr, sizeof fr[0], 16, &n, timeoutMs); }
    if (r != PUSHCORE_OK && r != PUSHCORE_BUSY) { err = std::format("pushcore_poll -> {} {}", r, m_api->lastError(src)); return false; }
    if (src != m_core && !n) {
        auto ps = pmSized<PushCoreStats>();
        if (m_api->stats(src, &ps) == PUSHCORE_OK && ps.pendingFrames == 0) RetireOld("drained");
    }
    if (src == m_core && !n) return Settle(err);
    // the new graph's own output for the handover frame (and anything before it) is not shown: the old graph's is
    uint32_t kept = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (m_over.Drops(m_core, src, fr[i].pts100ns)) { m_api->presented(src, fr[i].lease, nullptr); continue; }
        fr[kept++] = fr[i];
    }
    n = kept;
    // the output info (HDR metadata, multiplier) re-read once per poll that delivers the core's frames, before they are tagged
    if (src == m_core && n) SyncOutputInfo(m_api, m_core, m_out, [](const std::string& s) { Log(s); });
    bool retire = false;
    for (uint32_t i = 0; i < n; ++i) retire |= m_over.Last(src, fr[i]);
    for (uint32_t i = 0; i < n && !keeps; ++i) Handed(fr[i].kind == PUSHCORE_FRAME_GENERATED);
    if (rawOut) {      // zero copy: the caller converts on the device; nothing is read back
        for (uint32_t i = 0; i < n; ++i) {
            const bool drawn = rawOut(fr[i], err);
            m_api->presented(src, fr[i].lease, drawn ? m_ctx.Get() : nullptr);
            out.push_back({ fr[i].pts100ns, fr[i].kind == PUSHCORE_FRAME_GENERATED, nullptr });
        }
        if (retire) RetireOld("after its last frame");
        return true;
    }
    for (uint32_t i = 0; i < n; ++i) {
        OutImage img;
        const uint32_t w = handW ? handW : fr[i].width ? fr[i].width : m_out.width, h = handH ? handH : fr[i].height ? fr[i].height : m_out.height;
        if (!alloc || !alloc(w, h, img)) {
            for (uint32_t j = i; j < n; ++j) m_api->presented(src, fr[j].lease, nullptr);
            err = "cannot allocate an output frame"; return false;
        }
        if (!Readback(src, fr[i], img, err)) {
            if (release) release(img.handle);
            for (uint32_t j = i + 1; j < n; ++j) m_api->presented(src, fr[j].lease, nullptr);
            return false;
        }
        const bool gen = fr[i].kind == PUSHCORE_FRAME_GENERATED;
        if (tag) tag(fr[i].pts100ns, gen, img.handle);
        out.push_back({ fr[i].pts100ns, gen, img.handle });
    }
    if (retire) RetireOld("after its last frame");
    return true;
}

} // namespace pmvs
