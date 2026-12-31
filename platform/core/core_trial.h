// platform/core/core_trial.h - one trial of the Windows core (logic/measure/trial.h): the plan a player would run on this PC if what nobody measured cost as
// little as it could, run through the interface a player uses with a drawn film, as fast as the core takes it, and what its parts took into the one
// store. For a child process that ends with it: a driver that breaks takes the child alone. Who may start one, and when, is the caller's business
#pragma once
#ifdef _WIN32
#include <d3d11_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "../../base/clock.h"
#include "../../logic/auto/decide_text.h"   // Decide and its words
#include "../../logic/auto/learned_costs.h"
#include "../../logic/measure/drawn_film.h"
#include "../../logic/measure/frame_time.h"
#include "../../logic/measure/robust.h"
#include "../../logic/settings/route_tells.h"   // StagesWith
#include "../../logic/settings/same_graph.h"   // PlanSettings
#include "../../logic/settings/to_core.h"
#include "../display/reader.h"
#include "../os/load_look.h"
#include "../os/power.h"
#include "../store/cost_file.h"
#include "../store/registry.h"
#include "core_account.h"
#include "graph_open.h"
#include "loader.h"

namespace pm::core_trial {
using Microsoft::WRL::ComPtr;

inline constexpr size_t kPictures = kAnimeSrLearnMinSamples;   // the least that teach a cost, after the first seconds (account.h kColdFor)
inline constexpr uint32_t kPolled = 16, kPollMs = 5;   // what one poll hands out, and waits

// the drawn film (logic/measure/drawn_film.h), kept on the card
class CardFilm {
public:
    CardFilm(ID3D11Device* dev, const measure::TrialFilm& f)
    {
        const measure::DrawnFilm drawn(f, true);
        for (uint32_t n = 0; n < measure::DrawnFilm::kDrawn; ++n) {
            const auto& p = drawn.At(n);
            D3D11_TEXTURE2D_DESC d{}; d.Width = UINT(f.w); d.Height = UINT(f.h); d.MipLevels = d.ArraySize = 1; d.Format = f.hdr ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
            d.SampleDesc = { 1, 0 }; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            const D3D11_SUBRESOURCE_DATA from{ p.plane[0].data(), UINT(p.pitch[0]), 0 };
            dev->CreateTexture2D(&d, &from, &t_[n]);
        }
    }
    ID3D11Texture2D* At(uint64_t i) const { return t_[measure::DrawnFilm::Nth(i)].Get(); }
private:
    ComPtr<ID3D11Texture2D> t_[measure::DrawnFilm::kDrawn];
};

// the card's device as a player makes it
inline ComPtr<ID3D11Device> DeviceOf(uint64_t luid)
{
    ComPtr<IDXGIAdapter> a; ComPtr<ID3D11Device> d; ComPtr<ID3D10Multithread> many; const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_1;
    a.Attach(AdapterWithLuid(luid));
    if (a && SUCCEEDED(D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, &d, nullptr, nullptr)) && SUCCEEDED(d.As(&many)))
        many->SetMultithreadProtected(TRUE);
    return d;
}

// what the program that runs trials says: where the core and its runtimes lie, its parts' versions in one line, the film, how many runs a cost must
// have to count (1: the whole search; kFilmsKept: a later start of the app), what is given up, and who hears what
struct Ask {
    std::wstring dll, root; std::string parts; size_t film = 0; int runs = 1; measure::Names given;
    std::function<void(const std::string& word, const std::string& text)> say;   // "open" <cost> before it runs, "missing" <cost> after it; "log" <text>
};
// this PC for the trials' state: its card, its driver, its parts
inline std::string PcOf(const GpuAdapter& card, const std::string& parts) { return learned::CardOf(card.name) + " | " + DriverText(card.driver) + " | " + parts; }

inline measure::TrialStep::Is Run(const Ask& ask)
{
    using Is = measure::TrialStep::Is;
    const auto log = [&](const std::string& t) { ask.say("log", t); };
    if (platform::OnBattery()) { log("on battery: nothing is measured"); return Is::Stopped; }
    const Core core = LoadCore(ask.dll, ask.root);
    if (!core) { log(core.why); return Is::Absent; }
    const GpuAdapter card = FirstGpu(); auto caps = pmSized<PushCoreCaps>();
    if (core.api.capabilities(card.luid, ask.root.c_str(), &caps) != PUSHCORE_OK) { log(caps.reason[0][0] ? caps.reason[0] : "the core does not answer for this card"); return Is::Absent; }
    constexpr RouteId kRoute = kRoutePcMpv;
    const Gpu g = GpuOf(&caps, StagesWith(kRoute, core.api.now), [](const char* t) { return stored::Wide(t); });
    const learned::Who who{ learned::CardOf(g.name), DriverText(card.driver) };
    const measure::TrialFilm& f = measure::kTrialFilms[ask.film];
    Source src; src.w = uint32_t(f.w); src.h = uint32_t(f.h); src.fps = double(f.fpsNum) / f.fpsDen; src.hdr = src.tenBit = f.hdr;
    const Costs first(FirstCostsOf(g.name, g.family));
    const Settings s = LoadSettings(); Display d = QueryDisplay(nullptr, s.vrr, g.nvidia()); d.fullscreen = true;   // a film is watched full screen

    const std::string pc = PcOf(card, ask.parts);
    const measure::TrialState done = cost_file::Trials(pc);
    const learned::Asked a = learned::Next(cost_file::Load(), who, first, done, ask.runs, ask.given, [&](const Costs& c) { return Decide(s, src, d, c, g); });
    if (a.open.empty()) return Is::Known;
    for (const std::string& n : a.open) ask.say("open", n);
    cost_file::ChangeTrials(pc, [&](measure::TrialState& t) { for (const std::string& n : a.open) ++t.tried[n]; });   // before it runs: what breaks is counted too
    const int64_t at = cost_file::NowMs();   // after the state is written: a figure older than it does not count

    CoreIn in; in.route = kRoute; in.display = &d; in.visW = src.w; in.visH = src.h; in.hdrOut = d.hdr; in.srcHdr = src.hdr;
    GraphOpen open; open.api = &core.api; open.dev = DeviceOf(card.luid); open.root = ask.root; open.say = log;
    if (!open.dev) { log("no Direct3D 11 device"); return Is::Absent; }
    constexpr int kLimited = 1, kBt709 = 1, kBt2020 = 9, kPq = 16;   // FFmpeg's numbers
    auto& si = open.si; si = pmSized<PushCoreStreamInfo>(); si.width = src.w; si.height = src.h; si.format = f.hdr ? PUSHCORE_INPUT_P010 : PUSHCORE_INPUT_NV12; si.fpsNum = f.fpsNum; si.fpsDen = f.fpsDen;
    si.range = kLimited; si.matrix = si.primaries = f.hdr ? kBt2020 : kBt709; si.transfer = f.hdr ? kPq : kBt709; si.displayHdr = d.hdr;
    std::string why; const PlanSettings ps = ToCore<PlanSettings>(s, a.plan, in);
    const std::unique_ptr<PushCore, decltype(core.api.close)> run(open(ps, 0, why), core.api.close);
    if (!run) { log("the plan does not start: " + why); return Is::Broke; }

    const CardFilm drawn(open.dev.Get(), f); ComPtr<ID3D11DeviceContext> ctx; ComPtr<ID3D11DeviceContext4> waits; open.dev->GetImmediateContext(&ctx); ctx.As(&waits);
    platform::LookNow others({ learned::ForeignShare(s.preset), false, card.luid });
    CoreAccount account; int64_t begun = 0, warm = 0; constexpr double kSecond100ns = 10000000.0;
    for (uint64_t i = 0; account.Pictures().size() < kPictures;) {   // a plan that gives no pictures is ended by the caller's limit
        while (core.api.canSubmit(run.get())) {
            const int r = core.api.submit(run.get(), drawn.At(i), 0, int64_t(double(i) * kSecond100ns / src.fps), i ? 0 : PUSHCORE_SUBMIT_DISCONTINUITY, nullptr);
            if (r == PUSHCORE_BUSY) break;
            if (r != PUSHCORE_OK) { log(std::string("it does not take a picture: ") + core.api.lastError(run.get())); return Is::Broke; }
            ++i;
        }
        PushCoreFrame out[kPolled]{}; uint32_t n = 0;
        if (core.api.poll(run.get(), out, sizeof out[0], kPolled, &n, kPollMs) != PUSHCORE_OK) { log(std::string("it broke off: ") + core.api.lastError(run.get())); return Is::Broke; }
        for (uint32_t k = 0; k < n; ++k) { if (waits) waits->Wait(out[k].readyFence, out[k].readyValue); core.api.presented(run.get(), out[k].lease, ctx.Get()); }
        ctx->Flush();
        const int64_t now = Mono100ns();
        if (n && !begun) begun = now;
        if (begun && !warm && now - begun >= measure::kColdFor) { others.look(); warm = Mono100ns(); CoreAccount::Batch cold; do CoreAccount::Take(core.api, run.get(), cold); while (cold.n == cold.t.size()); }
        if (warm) account.Read(core.api, run.get(), now, 0);
    }
    uint32_t state = others.look();
    if (state & measure::kLoaded) cost_file::ChangeTrials(pc, [&](measure::TrialState& t) { for (const std::string& n : a.open) t.tried[n] = std::max(0, t.tried[n] - 1); });   // beside other programs it was no try

    // what ran is what was asked for; else it teaches nothing of the plan
    auto st = pmSized<PushCoreStats>(); core.api.stats(run.get(), &st); auto shown = pmSized<PushCoreOutputInfo>(); core.api.outputInfo(run.get(), &shown);
    Choice ran = a.plan; ran.outW = shown.width; ran.outH = shown.height;
    const bool made = ps.multiplier < 2 || (st.fgBackend == ps.fgBackend && !st.fgFallback), up = !ps.sr || st.srMethod == ps.srMethod;
    log(shown.description);
    auto sum = pmSized<PushCoreAccountSum>(); std::array<PushCoreElementCost, 2 * size_t(measure::element::Count)> rows{}; uint32_t parts = 0;
    if (core.api.account) core.api.account(run.get(), CoreAccount::kWindowMs, &sum, rows.data(), uint32_t(sizeof rows[0]), uint32_t(rows.size()), &parts);
    state |= sum.state & measure::kResting;
    const auto p95 = [&](auto&& ms) {
        std::vector<double> v; for (const auto& p : account.Pictures()) if (const double x = ms(p.t); x > 0) v.push_back(x);
        std::sort(v.begin(), v.end()); return v.empty() ? 0.0 : measure::nearestRank(v.data(), v.size(), measure::kHigh);
    };
    const double pix = Pix(ran.outW, ran.outH); Costs shape = first; const bool signs = ps.multiplier >= 2 && (ps.holdFlags & PUSHCORE_HOLD_SIGNS);
    const auto took = [&](const std::string& n) -> double {   // the ms of one cost, as the store keeps them
        if (n.starts_with("FgScale")) return made ? p95([&](const PushCoreGpuTiming& t) { return measure::FrameTime(t, signs).fgMs; }) : 0;
        if (n.starts_with("Nr")) return p95([](const PushCoreGpuTiming& t) { return t.nrMs; });
        if (n == "Hdr4kMs") return p95([](const PushCoreGpuTiming& t) { return t.videoHdrMs; });
        if (n == "Base4kMs") return Rest4k(first, p95([&](const PushCoreGpuTiming& t) { return measure::FrameTime(t, signs).restMs; }), int(ps.multiplier), pix) * pix * first.card;
        if (n == "Deband1080Ms" || n == "GrainMs") { const auto e = n.starts_with("Grain") ? measure::element::Grain : measure::element::Deband; for (uint32_t k = 0; k < parts; ++k) if (rows[k].element == uint32_t(e) && !rows[k].side) return rows[k].msP95; return 0; }
        return up ? p95([](const PushCoreGpuTiming& t) { return t.srMs; }) : 0;
    };
    measure::StoredCosts mine;
    for (const std::string& n : a.open) {
        const double ms = took(n); const measure::CostKey key = learned::KeyOf(n, ran, f.w, f.h);
        const bool kept = ms > 0 && learned::PutMs(mine, shape, who, key, ms, at, account.Pictures().size(), state, measure::Taken::Trial);
        if (!kept) ask.say("missing", n);
        log(std::format("{}: {} {} {}x, {}x{} to {}x{}, {:.3f} ms{}{}{}", n, key.method, key.level, key.times, key.inW, key.inH, key.outW, key.outH, ms, kept ? "" : ", not kept",
            state & measure::kLoaded ? ", in doubt: other programs used the card" : state & measure::kWatched ? "" : ", in doubt: nobody could look", state & measure::kResting ? ", at most" : ""));
    }
    if (cost_file::Add(mine) == StoreSave::Failed) { log("the figures cannot be written"); return Is::Stopped; }
    return Is::Ran;
}

}  // namespace pm::core_trial
#endif
