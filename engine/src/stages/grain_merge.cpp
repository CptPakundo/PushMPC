// grain_merge.cpp: the grain stage's merge (grain.h): the ring, the GPU seed, align, median and warp, and the residual-weighted merge
#include "engine/src/stages/grain.h"
#include "engine/src/stages/grain_passes.h"
#include "logic/picture/grain.h"   // the strength rule (GrainStrength x measured level)
#include "veyra/Log.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>

namespace pushmpc::core {

namespace {
struct KeepCs {   // the caller's compute state (the immediate context is the host's): every slot the merge and the chain bind, put back at the end
    ID3D11DeviceContext* c; ComPtr<ID3D11ComputeShader> cs; ComPtr<ID3D11Buffer> cb; ID3D11ShaderResourceView* srv[8] = {}; ID3D11UnorderedAccessView* uav[kAlignUavs] = {};
    explicit KeepCs(ID3D11DeviceContext* ctx) : c(ctx) { c->CSGetShader(&cs, nullptr, nullptr); c->CSGetConstantBuffers(0, 1, &cb); c->CSGetShaderResources(0, 8, srv); c->CSGetUnorderedAccessViews(0, kAlignUavs, uav); }
    ~KeepCs() {
        c->CSSetShader(cs.Get(), nullptr, 0); c->CSSetConstantBuffers(0, 1, cb.GetAddressOf()); c->CSSetShaderResources(0, 8, srv); c->CSSetUnorderedAccessViews(0, kAlignUavs, uav, nullptr);
        for (auto* v : srv) if (v) v->Release();
        for (auto* v : uav) if (v) v->Release();
    }
    KeepCs(const KeepCs&) = delete; KeepCs& operator=(const KeepCs&) = delete;
};
}  // namespace

void GrainStage::grainReset() {   // the stage as at open: at close, and when the setting goes off live
    gmResetStages();
    gmFormat = DXGI_FORMAT_UNKNOWN; gmW = gmH = 0; gmClock.Reset(); gmDedupe.Reset(); gmAnswered = gmNoLevels = false;
    gmm = GmmState{}; gm2 = Gm2State{}; grainWhy.clear();
}
void GrainStage::gmResetStages() {   // the worker first (it may read a mapped staging), then unmap and drop the textures
    gmWorker.reset();
    for (auto& g : gmStage) { if (g.state == kStageMapped && g.tex) imm->Unmap(g.tex.Get(), 0); g.tex.Reset(); g.state = 0; g.shot = 0; g.triplet = -1; g.lastCopy = 0; g.misses = 0; g.released.store(0); }
}
bool GrainStage::grainOff(const char* what, HRESULT hr) {
    gmm.broken = true; grainWhy = pushmpc::shaders::Failed(what, hr);
    veyra::log::warn("pushcore", "grain removal off: " + grainWhy); return false;
}
bool GrainStage::grainShaders(bool nv) {
    if (gmm.broken || (gmm.csEp && gmm.nv12 == nv)) return !gmm.broken;
    const auto t = Clock::now(); HRESULT hr = S_OK;
    gmm = GmmState{}; gm2 = Gm2State{}; gmm.nv12 = nv;
    auto l = pushmpc::grainshaders::For(gmm, nv);
    for (const auto& w : pushmpc::grainshaders::For(gm2, nv, d11Doubles())) l.push_back(w);
    if (const char* e = pushmpc::shaders::Create(d11.Get(), l, hr)) return grainOff(e, hr);
    veyra::log::info("pushcore", std::format("grain merge: {} shaders from the core's own bytecode in {:.1f} ms", l.size(), std::chrono::duration<double, std::milli>(Clock::now() - t).count()));
    return true;
}
// P528 / P620g: this centre's cut buffer -> the read-back ring (unconditional: the shot clock needs every centre's flag)
void GrainStage::cutCopy(uint64_t s, const pushmpc::grainmerge::Consts& c) {
    const int k = gmm.cutNext; gmm.cutNext = (k + 1) % 8;
    if (gmm.cutTag[k] >= 0) { ++gmm.cutDropped; veyra::log::info("pushcore", std::format("grain merge cut: centre {} not read back (ring full), {} dropped", gmm.cutTag[k], gmm.cutDropped)); }
    imm->CopyResource(gmm.cutSt[k].Get(), gmm.cutB.Get()); gmm.cutTag[k] = int64_t(s - 1); gmm.cutAt[k] = s; gmm.epHost[k] = c.pad0; gmm.epEn[k] = c.pad1 != 0;
}
void GrainStage::grainMergeRun(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, int64_t pts, uint32_t submitFlags, bool shownUsed) {
    namespace gq = pushmpc::grainmerge;
    gmm.merged = false;
    if (gmm.broken || (sd.Format != DXGI_FORMAT_P010 && sd.Format != DXGI_FORMAT_NV12)) return;   // P566 (N7): NV12 too
    const uint32_t vw = std::min<uint32_t>(sd.Width, quick_->active() ? *quickW_ : config_->stream.width), vh = std::min<uint32_t>(sd.Height, quick_->active() ? *quickH_ : config_->stream.height);
    auto bad = [&](const char* what, HRESULT hr) { (void)grainOff(what, hr); };
    HRESULT hr = S_OK;
    if (!grainShaders(sd.Format == DXGI_FORMAT_NV12)) return;
    if (!gmm.init || gmm.w != sd.Width || gmm.h != sd.Height || gmm.vw != vw || gmm.vh != vh || gmm.fmt != sd.Format) {   // the ring and the chain start again, with their shaders
        { const pushmpc::grainshaders::Ring keep = gmm; gmm = GmmState{}; static_cast<pushmpc::grainshaders::Ring&>(gmm) = keep; }
        { const pushmpc::grainshaders::Chain keep = gm2; gm2 = Gm2State{}; static_cast<pushmpc::grainshaders::Chain&>(gm2) = keep; }
        gmm.fmt = sd.Format; gmm.nv12 = sd.Format == DXGI_FORMAT_NV12;
        const DXGI_FORMAT lv = gmm.nv12 ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT;   // the luma plane's view format
        if (gmm.nv12) {   // P566 (N8): typed-UAV support on this device, logged (the CreateUnorderedAccessView result below is the off switch)
            D3D11_FEATURE_DATA_FORMAT_SUPPORT f1{DXGI_FORMAT_NV12, 0}, r1{DXGI_FORMAT_R8_UINT, 0};
            D3D11_FEATURE_DATA_FORMAT_SUPPORT2 f2{DXGI_FORMAT_NV12, 0}, r2{DXGI_FORMAT_R8_UINT, 0};
            const HRESULT h1 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT, &f1, sizeof f1), h2 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &f2, sizeof f2);
            const HRESULT h3 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT, &r1, sizeof r1), h4 = d11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &r2, sizeof r2);
            veyra::log::info("pushcore", std::format("grain merge NV12 typed UAV: NV12 typed-UAV {} typed-store {} (0x{:08x}/0x{:08x}) | R8_UINT typed-UAV {} typed-store {} (0x{:08x}/0x{:08x})",
                SUCCEEDED(h1) && (f1.OutFormatSupport & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) ? "yes" : "no", SUCCEEDED(h2) && (f2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE) ? "yes" : "no", uint32_t(h1), uint32_t(h2),
                SUCCEEDED(h3) && (r1.OutFormatSupport & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) ? "yes" : "no", SUCCEEDED(h4) && (r2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE) ? "yes" : "no", uint32_t(h3), uint32_t(h4)));
        }
        if (gTestOptions.flags & PUSHCORE_TEST_GRAIN_LEVELS) { std::copy_n(gTestOptions.grainLevels, kBands, gmm.sd); gmm.sdPinned = true; }
        {   // P527: the cut statistic's 3-uint buffer (+ the read-back ring)
            D3D11_BUFFER_DESC cd{}; cd.ByteWidth = 16; cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(hr = d11->CreateBuffer(&cd, nullptr, &gmm.cutB))) return bad("cut buffer", hr);
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = DXGI_FORMAT_R32_UINT; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = 4;
            D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = DXGI_FORMAT_R32_UINT; uv.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; uv.Buffer.FirstElement = 0; uv.Buffer.NumElements = 4;
            if (FAILED(hr = d11->CreateShaderResourceView(gmm.cutB.Get(), &sv, &gmm.cutS)) || FAILED(hr = d11->CreateUnorderedAccessView(gmm.cutB.Get(), &uv, &gmm.cutU))) return bad("cut views", hr);
            uv.Buffer.NumElements = kCutWords; if (FAILED(hr = d11->CreateUnorderedAccessView(gmm.cutB.Get(), &uv, &gmm.cutU3))) return bad("cut view 0..2", hr);   // P529
            { const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU.Get(), z); }   // P529: the epoch starts at 0 with the host count
            cd.Usage = D3D11_USAGE_STAGING; cd.BindFlags = 0; cd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            for (auto& st : gmm.cutSt) if (FAILED(hr = d11->CreateBuffer(&cd, nullptr, &st))) return bad("cut staging", hr);
        }
        D3D11_TEXTURE2D_DESC d{}; d.Width = sd.Width; d.Height = sd.Height; d.MipLevels = 1; d.ArraySize = 1; d.Format = gmm.fmt; d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = lv; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;
        for (int k = 0; k < kTriplet; ++k) {
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.ring[k]))) return bad("ring texture", hr);
            if (FAILED(hr = d11->CreateShaderResourceView(gmm.ring[k].Get(), &rv, &gmm.ringV[k]))) return bad("ring luma view", hr);
        }
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;   // P418: the shown centre frame (P010, luma written by the last pass)
        if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.shown))) return bad("shown texture", hr);
        { D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = lv; uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
          if (FAILED(hr = d11->CreateUnorderedAccessView(gmm.shown.Get(), &uv, &gmm.shownU))) return bad("shown luma UAV", hr); }
        d.Width = vw; d.Height = vh; d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        for (int k = 0; k < kTriplet; ++k) {
            if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &gmm.tf[k]))) return bad("temp texture", hr);
            if (FAILED(hr = d11->CreateShaderResourceView(gmm.tf[k].Get(), nullptr, &gmm.tfs[k])) || FAILED(hr = d11->CreateUnorderedAccessView(gmm.tf[k].Get(), nullptr, &gmm.tfu[k]))) return bad("temp views", hr);
        }
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(gq::Consts); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(hr = d11->CreateBuffer(&bd, nullptr, &gmm.cb))) return bad("constant buffer", hr);
        gmm.init = true; gmm.w = sd.Width; gmm.h = sd.Height; gmm.vw = vw; gmm.vh = vh;
        veyra::log::info("pushcore", std::format("grain merge on: {}x{} {} luma (texture {}x{}), levels {} {} {} {} {} {}, centre = the previous frame",
            vw, vh, gmm.nv12 ? "NV12 (8-bit, GM_NV12)" : "P010", sd.Width, sd.Height, gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
    }
    if ((submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) && gmm.frames) {   // a seek / new segment: the ring starts again (frame 0 = this one)
        veyra::log::info("pushcore", std::format("grain merge: discontinuity after {} frame(s), the count starts again", gmm.frames));
        gmm.frames = 0;
        for (auto& t : gmm.cutTag) t = -1;   // P528: a centre from before the reset never feeds the clock
        if (gmm.cutU) { const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU.Get(), z); } gmm.epSeen = gmm.epConsumed = 0;   // P529: epoch and host count reset together
    }
    const int i = int(gmm.frames % 3);
    imm->CopySubresourceRegion(gmm.ring[i].Get(), 0, 0, 0, 0, src, srcSub, nullptr);
    const uint64_t s = gmm.frames++;   // this frame; the centre is s - 1
    gmm.prevPts = pts;
    if (s < 2) return;
    // P499 (2b-2): with the meter on and no pinned levels, gmm.sd = the meter's per-band published levels of the current shot (one
    // frame-wide vector, both arms); before that shot's table (frame ~23 + worker time), on another shot and on clip abstain: 0 (passthrough).
    // P551: the merge strength is not the level itself: pm::grain::MergeStrength below makes it GrainStrength (default 0.5) x the level.
    bool stLog = false;   // P551: log the strength + uploaded constants once per levels change
    if (!gmm.sdPinned && grainOn()) {
        pushmpc::grainmeter::Worker* lw = gmWorker.get();
        const bool on = lw && lw->Levels(gmClock.shot, gmm.sd);
        if (!lw) for (double& v : gmm.sd) v = 0;
        if (int(on) != gmm.sdLogged) {
            gmm.sdLogged = int(on);
            veyra::log::info("pushcore", std::format("grain merge: shot {} levels {} (from the meter) {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g}", gmClock.shot,
                on ? "on" : "off (no table for this shot yet / abstain / clean)", gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
            for (int b = 0; b < kBands; ++b) gmm.sdLast[b] = gmm.sd[b];
            stLog = true;
        } else if (on && !std::equal(gmm.sd, gmm.sd + kBands, gmm.sdLast)) {   // P510: the 4th triplet refines the early (3-triplet) levels: a driver reads the final ones here
            for (int b = 0; b < kBands; ++b) gmm.sdLast[b] = gmm.sd[b];
            veyra::log::info("pushcore", std::format("grain merge: shot {} levels refined (from the meter) {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g}", gmClock.shot,
                gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
            stLog = true;
        }
    }
    double st[6]; pm::grain::MergeStrength(gmm.sd, config_->settings.grainStrength, gmm.sdPinned || !grainOn(), st);   // the merge's sD = GrainStrength x the meter level
    gq::Consts c = gq::MakeConsts(st, vw, vh);
    if (stLog) veyra::log::info("pushcore", std::format("grain merge strength: shot {} scale {:.17g} level {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} | consts sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} | 3sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
        gmClock.shot, pm::grain::StrengthOf(config_->settings.grainStrength), gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5],
        c.s2[0][3], c.s2[1][3], c.s2[2][3], c.s2[3][3], c.s2[4][3], c.s2[5][3], c.s2[0][2], c.s2[1][2], c.s2[2][2], c.s2[3][2], c.s2[4][2], c.s2[5][2]));
    const bool epEn = !gmm.sdPinned && grainOn();   // P529: the epoch gate only when the levels come from the meter (pinned: shot-independent, the clock never runs)
    c.pad0 = gmm.epConsumed; c.pad1 = epEn ? 1u : 0u;
    imm->UpdateSubresource(gmm.cb.Get(), 0, nullptr, &c, 0, 0);
    // Asked once per centre: does the aligned chain run on it? Then it only supplies the two neighbours, warped onto the centre, and the merge below runs on them
    // (its shaders for float neighbours); else (nothing held, switched off live, under 512, no doubles) the same merge runs on the raw neighbours.
    const bool chain = shownUsed && grainOn() && gm2Ready(vw, vh);
    if (gmm.broken) return;   // the chain's set-up failed: the centre goes out as it is
    const KeepCs keep(imm.Get());
    imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf());
    const UINT gx = Groups(vw), gy = Groups(vh);
    ID3D11ShaderResourceView* gt = gmm.ringV[(s - 1) % kTriplet].Get(); ID3D11ShaderResourceView* w0 = gmm.ringV[(s - 2) % kTriplet].Get(); ID3D11ShaderResourceView* w1 = gmm.ringV[s % kTriplet].Get();
    {   // P528: earlier centres' flags, never waits (oldest first); a trip vs w0 is a cut the shot clock counts (one cut trips w0 on one centre only)
        for (int j = 0; j < 8; ++j) { const int k = (gmm.cutNext + j) % 8;
            if (gmm.cutTag[k] < 0) continue;
            D3D11_MAPPED_SUBRESOURCE m{};
            if (FAILED(imm->Map(gmm.cutSt[k].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) continue;
            const auto* u = static_cast<const uint32_t*>(m.pData); const uint32_t a = u[0], c0 = u[1], c1 = u[2], ep = u[3]; imm->Unmap(gmm.cutSt[k].Get(), 0);
            const bool f0 = gq::CutTrip(a, c0), f1 = gq::CutTrip(a, c1);
            if (ep > gmm.epSeen) { gmMergeCuts += ep - gmm.epSeen; gmm.epSeen = ep; }   // P529: from the GPU epoch (a dropped ring slot never leaves the host behind)
            if (f0) veyra::log::info("pushcore", std::format("grain merge cut: centre {} active {} changed_w0 {} changed_w1 {} trip_w0 {} trip_w1 {} passthrough {} lag {} mergeCuts {} epoch {} host {} gated {}",
                gmm.cutTag[k], a, c0, c1, int(f0), int(f1), int(f0 || f1), s - gmm.cutAt[k], gmMergeCuts, ep, gmm.epHost[k], int(gmm.epEn[k] && ep != gmm.epHost[k])));
            gmm.cutTag[k] = -1;
        }
    }
    if (chain) {
        ID3D11ShaderResourceView* warped[2] = {}; gm2Run(s, warped);
        if (gmm.broken) return;   // a texture of the chain was refused
        w0 = warped[0]; w1 = warped[1]; imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf());
    }
    {   // P527: the whole-frame cut statistic of this centre (no lag: the last pass reads it below as t7), then P529 the epoch (+1 on a trip vs w0) and its read-back
        const UINT z[4] = {}; imm->ClearUnorderedAccessViewUint(gmm.cutU3.Get(), z);   // P529: elements 0..2 (the epoch stays)
        ID3D11ShaderResourceView* sv[3] = {gt, w0, w1}; ID3D11UnorderedAccessView* uv[4] = {nullptr, nullptr, nullptr, gmm.cutU.Get()};
        ID3D11ShaderResourceView* nul[3] = {}; ID3D11UnorderedAccessView* nuu[4] = {};
        imm->CSSetShader((chain ? gm2.cutW : gmm.csCut).Get(), nullptr, 0); imm->CSSetShaderResources(0, kCutSrvs, sv); imm->CSSetUnorderedAccessViews(0, 4, uv, nullptr);
        imm->Dispatch(CutGroups(vw), CutGroups(vh), 1);
        if (!gmm.cutLogged) { gmm.cutLogged = true; veyra::log::info("pushcore", "grain merge cut guard (P620g): statistic = WARPED neighbours in the FULL chain (after the warp); raw neighbours on the other paths"); }
        imm->CSSetShader(gmm.csEp.Get(), nullptr, 0); imm->Dispatch(1, 1, 1);
        imm->CSSetShaderResources(0, kCutSrvs, nul); imm->CSSetUnorderedAccessViews(0, 4, nuu, nullptr);
        cutCopy(s, c);
    }
    auto pass = [&](int e, ID3D11ShaderResourceView* ti, ID3D11ShaderResourceView* t2, ID3D11UnorderedAccessView* to, ID3D11UnorderedAccessView* o) {
        ID3D11ShaderResourceView* sv[5] = {gt, w0, w1, ti, t2}; ID3D11UnorderedAccessView* uv[2] = {to, o};
        ID3D11ShaderResourceView* nul[5] = {}; ID3D11UnorderedAccessView* nuu[2] = {};
        imm->CSSetShader((chain ? gm2.mf : gmm.cs)[e].Get(), nullptr, 0); imm->CSSetShaderResources(0, kMergeSrvs, sv); imm->CSSetUnorderedAccessViews(0, 2, uv, nullptr); imm->Dispatch(gx, gy, 1);
        imm->CSSetShaderResources(0, kMergeSrvs, nul); imm->CSSetUnorderedAccessViews(0, 2, nuu, nullptr);
    };
    // P558 (bit-exact savings): all levels 0 = passthrough (P525 ceiling: merge == centre byte for byte), so the shown centre stays the raw copy; the
    // shown picture unused (no hold: FG + held frames / quick VSR / ...): no merge at all. The ring, the cut statistic and the epoch above always run
    // (with the chain also its warped neighbours: the statistic counts on them).
    const bool zero = std::all_of(st, st + 6, [](double v) { return v == 0.0; });
    if (shownUsed)   // P418: the centre frame as it is (chroma, padding), then the last pass into its luma: the picture its slot gets
        imm->CopySubresourceRegion(gmm.shown.Get(), 0, 0, 0, 0, gmm.ring[(s - 1) % kTriplet].Get(), 0, nullptr);
    if (shownUsed && !zero) {
        pass(0, nullptr, nullptr, gmm.tfu[0].Get(), nullptr);              // T1
        pass(1, gmm.tfs[0].Get(), nullptr, gmm.tfu[1].Get(), nullptr);     // T2 = (g, r0, r1)
        pass(2, gmm.tfs[1].Get(), nullptr, gmm.tfu[2].Get(), nullptr);     // T3
        imm->CSSetShaderResources(kCutFlagSlot, 1, gmm.cutS.GetAddressOf());   // P527: the cut flag
        pass(kLastPass, gmm.tfs[2].Get(), gmm.tfs[1].Get(), nullptr, gmm.shownU.Get());
    }
    {   // P558: one line when the work set changes
        const int ws = int(shownUsed) << 1 | int(zero) << 2;
        if (ws != gmm.workLogged) { gmm.workLogged = ws; veyra::log::info("pushcore", std::format("grain merge work: shown {}, levels {} (centre {})",
            shownUsed ? (zero ? "passthrough copy" : "merged") : "skipped (unused: no hold)", zero ? "all 0" : "on", s - 1)); }
    }
    gmm.merged = shownUsed;
}
GrainStage::Gm2Tex& GrainStage::gm2Mk(uint32_t w, uint32_t h, DXGI_FORMAT f) {   // the same call order every frame -> the same textures
    Gm2State& g = gm2;
    if (g.next < g.pool.size()) return g.pool[g.next++];
    Gm2Tex& r = g.pool.emplace_back(); r.w = w; r.h = h; ++g.next;
    D3D11_TEXTURE2D_DESC d{}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = f; d.SampleDesc = {1, 0};
    d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(d11->CreateTexture2D(&d, nullptr, &r.t)) || FAILED(d11->CreateShaderResourceView(r.t.Get(), nullptr, &r.s)) || FAILED(d11->CreateUnorderedAccessView(r.t.Get(), nullptr, &r.u))) { g.broken = true; (void)grainOff("chain texture", d11->GetDeviceRemovedReason()); }
    return r;
}
bool GrainStage::gm2Init() {
    Gm2State& g = gm2;
    namespace gq = pushmpc::grainmerge;
    auto bad = [&](const char* what, HRESULT hr) { g.broken = true; return grainOff(what, hr); };
    HRESULT hr = S_OK;
    const bool nv = gmm.nv12;   // its shaders exist since grainShaders()
    D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(gq::AlignConsts); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(hr = d11->CreateBuffer(&bd, nullptr, &g.cbA))) return bad("align constants", hr);
    const uint32_t C = kGm2C, T = (gmm.vw / 8) * (gmm.vh / 8);   // the seed tile's size; the picture's blocks
    auto mkb = [&](Gm2Buf& r, UINT n, UINT stride) { D3D11_BUFFER_DESC d{}; d.ByteWidth = n * stride; d.BindFlags = D3D11_BIND_UNORDERED_ACCESS; d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; d.StructureByteStride = stride;
        return SUCCEEDED(hr = d11->CreateBuffer(&d, nullptr, &r.b)) && SUCCEEDED(hr = d11->CreateUnorderedAccessView(r.b.Get(), nullptr, &r.u)); };
    if (!mkb(g.bq, kGm2Offsets * T, 4) || !mkb(g.cl, T, 16) || !mkb(g.be, T, 16) || !mkb(g.fm, T, 8) || !mkb(g.gmd, 1, 8)) return bad("align buffers", hr);
    D3D11_TEXTURE2D_DESC d{}; d.Width = C; d.Height = C; d.MipLevels = 1; d.ArraySize = 1; d.Format = nv ? DXGI_FORMAT_NV12 : DXGI_FORMAT_P010; d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = nv ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;   // P655g: NV12 crops = the luma plane as R8_UINT
    for (int k = 0; k < kTriplet; ++k) if (FAILED(hr = d11->CreateTexture2D(&d, nullptr, &g.crop[k])) || FAILED(hr = d11->CreateShaderResourceView(g.crop[k].Get(), &rv, &g.cropV[k]))) return bad("crop", hr);
    {   // R7b-5e-2b (P476): the GPU seed (gm2Ready checked the doubles)
        const int n = int(C / 4); std::vector<double> wtab, tw; gq::PcPhaseCorrTables(n, wtab, tw);
        auto mks = [&](ComPtr<ID3D11Buffer>& b, ComPtr<ID3D11ShaderResourceView>* s, ComPtr<ID3D11UnorderedAccessView>* u, UINT cnt, UINT stride, const void* init) {
            D3D11_BUFFER_DESC bd2{}; bd2.ByteWidth = cnt * stride; bd2.Usage = init ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
            bd2.BindFlags = (s ? D3D11_BIND_SHADER_RESOURCE : 0) | (u ? D3D11_BIND_UNORDERED_ACCESS : 0); bd2.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd2.StructureByteStride = stride;
            D3D11_SUBRESOURCE_DATA sd{init, 0, 0};
            return SUCCEEDED(hr = d11->CreateBuffer(&bd2, init ? &sd : nullptr, &b)) && (!s || SUCCEEDED(hr = d11->CreateShaderResourceView(b.Get(), nullptr, s->ReleaseAndGetAddressOf())))
                && (!u || SUCCEEDED(hr = d11->CreateUnorderedAccessView(b.Get(), nullptr, u->ReleaseAndGetAddressOf()))); };
        D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth = 16; cbd.Usage = D3D11_USAGE_DEFAULT; cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_BUFFER_DESC sbd{}; sbd.ByteWidth = 16; sbd.Usage = D3D11_USAGE_STAGING; sbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(hr = d11->CreateBuffer(&cbd, nullptr, &g.cbP))) return bad("phasecorr constants", hr);
        if (!mks(g.winB, &g.winS, nullptr, UINT(n), 16, wtab.data()) || !mks(g.twB, &g.twS, nullptr, UINT(2 * (n - 1)), 16, tw.data())
            || !mks(g.pcB, nullptr, &g.pcBU, UINT(kTriplet * n * n), 16, nullptr) || !mks(g.pcMn, nullptr, &g.pcMnU, 2, 8, nullptr)
            || !mks(g.sdB[0], &g.sdS[0], &g.sdU[0], 1, 16, nullptr) || !mks(g.sdB[1], &g.sdS[1], &g.sdU[1], 1, 16, nullptr)) return bad("phasecorr buffers", hr);
        if (FAILED(hr = d11->CreateBuffer(&sbd, nullptr, &g.sdSt[0])) || FAILED(hr = d11->CreateBuffer(&sbd, nullptr, &g.sdSt[1]))) return bad("seed staging", hr);
        veyra::log::info("pushcore", "grain merge =2: the seed is the GPU phasecorr (double), no CPU wait");
    }
    g.init = true;
    return true;
}
// P516: the align chain: GPU-seeded neighbour codes (Sd at t4) -> centre / neighbour pyramids -> levels 3..0 -> 2 refine passes -> GaPix (+ seed) into
// fl[n] (W x H RG32, n = 0 / 1 = the neighbours src[1] / src[2]; src[0] = the centre). The caller saves and restores the CS state and sets g.next.
void GrainStage::gm2Chain(ID3D11ShaderResourceView* const src[3], Gm2Tex* fl[2]) {
    namespace gq = pushmpc::grainmerge;
    Gm2State& g = gm2; const uint32_t W = gmm.vw, H = gmm.vh;   // P560: the full picture
    ID3D11UnorderedAccessView* const nuu[kAlignUavs] = {}; ID3D11ShaderResourceView* const nul[7] = {};
    auto run = [&](ID3D11ComputeShader* cs, const gq::AlignConsts& c, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, ID3D11ShaderResourceView* p, ID3D11ShaderResourceView* su,
                   ID3D11UnorderedAccessView* ao, ID3D11UnorderedAccessView* po, UINT gx, UINT gy, UINT gz) {
        imm->UpdateSubresource(g.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, g.cbA.GetAddressOf());
        ID3D11ShaderResourceView* sv[4] = {a, b, p, su}; ID3D11UnorderedAccessView* uv[kAlignUavs] = {ao, g.bq.u.Get(), g.cl.u.Get(), g.be.u.Get(), g.fm.u.Get(), po, g.gmd.u.Get()};
        imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, kAlignUavs, uv, nullptr); imm->Dispatch(gx, gy, gz);
        imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, kAlignUavs, nuu, nullptr);
    };
    auto pick = [&](const gq::AlignConsts& c, ID3D11ShaderResourceView* pc, uint32_t nx, uint32_t ny, int R) {   // P564 A2: parallel pick (bit-identical)
        // P565: GaPickP only on dispatches with few cells (4K L3/L2); serial GaPick fills the GPU above that (P564 profile: L1 32K cells 1.07x, L0 130K 2.5x slower parallel)
        constexpr uint64_t kPkMaxCells = 16384;
        const int nn = (2 * R + 1) * (2 * R + 1); const uint32_t L = (uint64_t(nx) * ny <= kPkMaxCells) ? (nn > 128 ? 64u : nn > 32 ? 16u : 0u) : 0u;
        ID3D11ComputeShader* cs = L ? (L == 64 ? g.pkP64.Get() : g.pkP16.Get()) : nullptr;
        if (!cs) { run(g.pk.Get(), c, nullptr, nullptr, pc, nullptr, nullptr, nullptr, Groups(nx), Groups(ny), 1); return; }
        const uint32_t G = (nx * ny + (64 / L) - 1) / (64 / L);
        run(cs, c, nullptr, nullptr, pc, nullptr, nullptr, nullptr, std::min<uint32_t>(G, 32768u), (G + 32767u) / 32768u, 1);
    };
    auto R32 = DXGI_FORMAT_R32_FLOAT, RG32 = DXGI_FORMAT_R32G32_FLOAT;
    auto gauss = [&](const Gm2Tex& i) -> Gm2Tex& { gq::AlignConsts c = gq::MakeAlignConsts(i.h, i.w, 1, 0, 1, 0, false); Gm2Tex& t = gm2Mk(i.w, i.h, R32); Gm2Tex& o = gm2Mk(i.w, i.h, R32);
        run(g.gh.Get(), c, i.s.Get(), nullptr, nullptr, nullptr, t.u.Get(), nullptr, Groups(i.w), Groups(i.h), 1); run(g.gv.Get(), c, t.s.Get(), nullptr, nullptr, nullptr, o.u.Get(), nullptr, Groups(i.w), Groups(i.h), 1); return o; };
    auto bmean = [&](const Gm2Tex& i) -> Gm2Tex& { uint32_t w = i.w / 2, h = i.h / 2; gq::AlignConsts c = gq::MakeAlignConsts(h, w, 1, 0, 1, 0, false); Gm2Tex& o = gm2Mk(w, h, R32);
        run(g.bm.Get(), c, i.s.Get(), nullptr, nullptr, nullptr, o.u.Get(), nullptr, Groups(w), Groups(h), 1); return o; };
    Gm2Tex& centre = gm2Mk(W, H, R32); run(g.ci.Get(), gq::MakeAlignConsts(H, W, 1, 0, 1, 0, false), nullptr, nullptr, nullptr, src[0], centre.u.Get(), nullptr, Groups(W), Groups(H), 1);
    // the seeded inputs: the GPU seed straight from Sd (t4, GA_SD_SEED)
    auto codesS = [&](int n) -> Gm2Tex& {
        const gq::AlignConsts c = gq::MakeAlignConsts(H, W, 1, 0, 1, 0, false); Gm2Tex& o = gm2Mk(W, H, R32); ID3D11ShaderResourceView* s4 = g.sdS[n].Get();
        imm->CSSetShaderResources(4, 1, &s4); run(g.ci2.Get(), c, nullptr, nullptr, nullptr, src[1 + n], o.u.Get(), nullptr, Groups(W), Groups(H), 1);
        imm->CSSetShaderResources(4, 1, nul); return o; };
    // P619g (R3a item 2): the FULL chain is cut into submits (imm->Flush) per dispatch group: centre pyramid, each neighbour pyramid, each level,
    // each refine iteration, the pix pass. Output unchanged (a Flush only hands the queued work to the GPU).
    auto split = [&] { imm->Flush(); ++g.splits; };
    // the centre pyramid (once), then per neighbour: seeded neighbour pyramid, align chain, refine, pix + seed
    Gm2Tex* lt[4]; lt[0] = &gauss(centre); for (int l = 1; l < 4; ++l) lt[l] = &bmean(gauss(*lt[l - 1]));
    split();
    for (int n = 0; n < 2; ++n) {
        Gm2Tex* ln[4]; ln[0] = &gauss(codesS(n)); for (int l = 1; l < 4; ++l) ln[l] = &bmean(gauss(*ln[l - 1]));
        split();
        for (int l = kCoarsest; l >= 0; --l) {
            const uint32_t lw = lt[l]->w, lh = lt[l]->h; const gq::AlignConsts c0 = gq::MakeAlignConsts(lh, lw, 4, 1.0, kStayBias, 0, false);   // P560: per-axis (crop: 512 >> l both)
            const int nc = l == kCoarsest ? 1 : 3; Gm2Tex* P[3] = {};
            if (l == kCoarsest) { P[0] = &gm2Mk(c0.NX, c0.NY, RG32); const float z[4] = {}; imm->ClearUnorderedAccessViewFloat(P[0]->u.Get(), z); }
            else {
                const uint32_t N = c0.PNY * c0.PNX;
                if (!g.medLogged) veyra::log::info("pushcore", std::format("grain merge FULL: EXACT median at level {}: {} tiles (radix select, one group)", l, N));
                if (l == 0) g.medLogged = true;
                run(g.me.Get(), c0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, 1, 1, 1);
                for (int k = 0; k < kTriplet; ++k) { P[k] = &gm2Mk(c0.NX, c0.NY, RG32); gq::AlignConsts cc = c0; cc.CI = k;
                    run(g.ca.Get(), cc, nullptr, nullptr, nullptr, nullptr, nullptr, P[k]->u.Get(), Groups(c0.NX), Groups(c0.NY), 1); }
            }
            for (int k = 0; k < nc; ++k) {   // search (gpuchain's): warp_bil by the candidate, block sums, pick
                const int R = l == kCoarsest ? kGm2RC : kGm2RF; const gq::AlignConsts c = gq::MakeAlignConsts(lh, lw, R, l == kCoarsest ? 0.0 : 1.0, kStayBias, k, l == 0);
                Gm2Tex& wn = gm2Mk(lw, lh, R32);
                run(g.wb.Get(), c, nullptr, ln[l]->s.Get(), P[k]->s.Get(), nullptr, wn.u.Get(), nullptr, Groups(lw), Groups(lh), 1);
                run(g.blS.Get(), c, lt[l]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, Groups(lw / 8), Groups(lh / 8), 1);
                pick(c, P[k]->s.Get(), c.NX, c.NY, R);
            }
            const gq::AlignConsts cm = gq::MakeAlignConsts(lh, lw, 1, 0, 1, 0, false);
            run(g.md.Get(), cm, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, Groups(cm.NX), Groups(cm.NY), 1);
            split();
        }
        gq::AlignConsts cr = gq::MakeAlignConsts(H, W, 1, 0.0, 1.0, 0, true); const uint32_t NY = cr.NY, NX = cr.NX;
        Gm2Tex* Fc = &gm2Mk(NX, NY, RG32); { gq::AlignConsts c = cr; c.CI = 0; run(g.fd.Get(), c, nullptr, nullptr, nullptr, nullptr, nullptr, Fc->u.Get(), Groups(NX), Groups(NY), 1); }
        for (int it = 0; it < 2; ++it) {
            Gm2Tex& wn = gm2Mk(W, H, R32);
            run(g.wc.Get(), cr, nullptr, ln[0]->s.Get(), Fc->s.Get(), nullptr, wn.u.Get(), nullptr, Groups(W), Groups(H), 1);
            run(g.blS.Get(), cr, lt[0]->s.Get(), wn.s.Get(), nullptr, nullptr, nullptr, nullptr, Groups(W / 8), Groups(H / 8), 1);
            pick(cr, Fc->s.Get(), NX, NY, 1);
            Gm2Tex& Fn = gm2Mk(NX, NY, RG32); gq::AlignConsts c = cr; c.CI = 1; run(g.fd.Get(), c, nullptr, nullptr, nullptr, nullptr, nullptr, Fn.u.Get(), Groups(NX), Groups(NY), 1); Fc = &Fn;
            split();
        }
        fl[n] = &gm2Mk(W, H, RG32); ID3D11ShaderResourceView* s4 = g.sdS[n].Get(); imm->CSSetShaderResources(4, 1, &s4);
        run(g.px2.Get(), cr, nullptr, nullptr, Fc->s.Get(), nullptr, nullptr, fl[n]->u.Get(), Groups(W), Groups(H), 1); imm->CSSetShaderResources(4, 1, nul);
        split();
    }
}
// before gm2Run: the seed tile inside the picture, the size check, the doubles, the set-up at the picture's size; false = no chain on this centre
bool GrainStage::gm2Ready(uint32_t vw, uint32_t vh) {
    if (gm2.broken) return false;
    // P753g: a picture >= 512 x 512 that the default seed tile does not fit (e.g. 2048x858 scope) gets the seed tile moved inside it, so the
    // frame-wide chain runs; the default origin is kept where it fits
    if (!gm2.init && !gm2.cxySet) { gm2.cxySet = true; if (vw >= kGm2C && vh >= kGm2C && (vw < gm2.cx + kGm2C || vh < gm2.cy + kGm2C)) {
        gm2.cx = std::min(gm2.cx, vw - kGm2C) & ~1u; gm2.cy = std::min(gm2.cy, vh - kGm2C) & ~1u;
        veyra::log::info("pushcore", std::format("grain merge =2 (P753g): seed tile moved inside the {}x{} picture to ({},{})", vw, vh, gm2.cx, gm2.cy)); } }
    if (vw < gm2.cx + kGm2C || vh < gm2.cy + kGm2C) {
        if (!gm2.logged) { gm2.logged = true; veyra::log::info("pushcore", "grain merge =2: runs as =1 here (picture smaller than the meter tile): the frame-wide tile grid is R7b-6"); }
        return false;
    }
    if (gm2.init) return true;
    if (!d11Doubles()) { gm2.broken = true; veyra::log::info("pushcore", "grain merge: no GPU phasecorr seed on this device: the merge runs without alignment"); return false; }
    return gm2Init();
}
// s = this frame's ring count (centre = s - 1, neighbours s - 2 / s); called inside grainMergeRun, which keeps the caller's state: warped = the neighbours, warped onto the centre
void GrainStage::gm2Run(uint64_t s, ID3D11ShaderResourceView* (&warped)[2]) {
    namespace gq = pushmpc::grainmerge;
    const uint32_t W = gmm.vw, H = gmm.vh, C = kGm2C;   // P560: the full picture; the seed tile's size
    if (gm2.runs == 0) {
        veyra::log::info("pushcore", std::format("grain merge FULL (P560): the =2 chain on the full frame {}x{}; seed = the GPU phasecorr of the tile ({},{}) {} (no wait) applied frame-wide; median = EXACT; output = the whole shown luma", W, H, gm2.cx, gm2.cy, kGm2C));
        veyra::log::info("pushcore", std::format("grain merge =2: PRODUCT path (P619g): the aligned FULL chain with the EXACT median on {}", gmm.nv12 ? "NV12 (8-bit)" : "P010"));
    }
    const int ic = int((s - 1) % 3), ip = int((s - 2) % 3), in = int(s % 3);   // crop 0 = centre, 1 = t-1, 2 = t+1
    const D3D11_BOX box{gm2.cx, gm2.cy, 0, gm2.cx + C, gm2.cy + C, 1};
    imm->CopySubresourceRegion(gm2.crop[0].Get(), 0, 0, 0, 0, gmm.ring[ic].Get(), 0, &box);
    imm->CopySubresourceRegion(gm2.crop[1].Get(), 0, 0, 0, 0, gmm.ring[ip].Get(), 0, &box);
    imm->CopySubresourceRegion(gm2.crop[2].Get(), 0, 0, 0, 0, gmm.ring[in].Get(), 0, &box);
    gm2.next = 0;
    ID3D11UnorderedAccessView* const nuu[kAlignUavs] = {}; ID3D11ShaderResourceView* const nul[7] = {};
    auto run = [&](ID3D11ComputeShader* cs, const gq::AlignConsts& c, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, ID3D11ShaderResourceView* p, ID3D11ShaderResourceView* su,
                   ID3D11UnorderedAccessView* ao, ID3D11UnorderedAccessView* po, UINT gx, UINT gy, UINT gz) {
        imm->UpdateSubresource(gm2.cbA.Get(), 0, nullptr, &c, 0, 0); imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbA.GetAddressOf());
        ID3D11ShaderResourceView* sv[4] = {a, b, p, su}; ID3D11UnorderedAccessView* uv[kAlignUavs] = {ao, gm2.bq.u.Get(), gm2.cl.u.Get(), gm2.be.u.Get(), gm2.fm.u.Get(), po, gm2.gmd.u.Get()};
        imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, kAlignUavs, uv, nullptr); imm->Dispatch(gx, gy, gz);
        imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, kAlignUavs, nuu, nullptr);
    };
    auto R32 = DXGI_FORMAT_R32_FLOAT;
    auto codes = [&](int k) -> Gm2Tex& { Gm2Tex& o = gm2Mk(C, C, R32);
        run(gm2.ci.Get(), gq::MakeAlignConsts(C, C, 1, 0, 1, 0, false), nullptr, nullptr, nullptr, gm2.cropV[k].Get(), o.u.Get(), nullptr, Groups(C), Groups(C), 1); return o; };
    // seed: the GPU phasecorr on the 4x4 means of the centre and the unseeded neighbours
    Gm2Tex* raw[3] = {&codes(0), &codes(1), &codes(2)}; Gm2Tex* qmt[3] = {};
    for (int k = 0; k < kTriplet; ++k) {
        gq::AlignConsts c = gq::MakeAlignConsts(C / 4, C / 4, 1, 0, 1, 0, false); Gm2Tex& m = gm2Mk(C / 4, C / 4, R32);
        run(gm2.qm.Get(), c, raw[k]->s.Get(), nullptr, nullptr, nullptr, m.u.Get(), nullptr, Groups(C / 4), Groups(C / 4), 1);   // run() unbinds the UAV after
        qmt[k] = &m;
    }
    int gseed[2][2] = {}; double ggap[2] = {}; bool gHave = false; uint64_t gFrame = 0;
    {
        const UINT n = C / 4;
        if (gm2.sdPending) {   // the previous frame's seeds, lagged and without waiting (log only)
            bool ok = true; for (int k = 0; k < 2 && ok; ++k) { D3D11_MAPPED_SUBRESOURCE mp{};
                if (FAILED(imm->Map(gm2.sdSt[k].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mp))) { ok = false; break; }
                uint32_t u[4]; std::memcpy(u, mp.pData, 16); imm->Unmap(gm2.sdSt[k].Get(), 0); gseed[k][0] = int(u[0]); gseed[k][1] = int(u[1]); std::memcpy(&ggap[k], &u[2], 8); }
            if (ok) { gHave = true; gFrame = gm2.sdFrame; }
        }
        auto pc = [&](ID3D11ComputeShader* cs, UINT inv, UINT col, UINT base, UINT gx, UINT gy) {
            const UINT cb[4] = {n, inv, col, base}; imm->UpdateSubresource(gm2.cbP.Get(), 0, nullptr, cb, 0, 0);
            imm->CSSetShader(cs, nullptr, 0); imm->CSSetConstantBuffers(0, 1, gm2.cbP.GetAddressOf()); imm->Dispatch(gx, gy, 1); };
        for (int k = 0; k < 2; ++k) {   // a = the centre means, b = the neighbour's
            ID3D11ShaderResourceView* sv[4] = {qmt[0]->s.Get(), qmt[1 + k]->s.Get(), gm2.winS.Get(), gm2.twS.Get()};
            ID3D11UnorderedAccessView* uv[3] = {gm2.pcBU.Get(), gm2.pcMnU.Get(), gm2.sdU[k].Get()};
            imm->CSSetShaderResources(0, 4, sv); imm->CSSetUnorderedAccessViews(0, kPassUavs, uv, nullptr);
            pc(gm2.pcMean.Get(), 0, 0, 0, 2, 1); pc(gm2.pcPrep.Get(), 0, 0, 0, n * n / 64, 2);
            pc(gm2.pcFft.Get(), 0, 0, 0, n, 2); pc(gm2.pcFft.Get(), 0, 1, 0, n, 2);
            pc(gm2.pcCross.Get(), 0, 0, 0, n * n / 64, 1);
            pc(gm2.pcFft.Get(), 1, 0, 2 * n * n, n, 1); pc(gm2.pcFft.Get(), 1, 1, 2 * n * n, n, 1);
            pc(gm2.pcArg.Get(), 0, 0, 0, 1, 1);
            imm->CSSetShaderResources(0, 4, nul); imm->CSSetUnorderedAccessViews(0, kPassUavs, nuu, nullptr);
            imm->CopyResource(gm2.sdSt[k].Get(), gm2.sdB[k].Get());
        }
        gm2.sdPending = true; gm2.sdFrame = s - 1;
    }
    if (!gm2.broken) {
        // P516: the chain (seeded codes, pyramids, levels, refine, pix) on the ring frames
        Gm2Tex* fl[2] = {};
        ID3D11ShaderResourceView* const src[3] = {gmm.ringV[ic].Get(), gmm.ringV[ip].Get(), gmm.ringV[in].Get()};
        { const uint64_t sp0 = gm2.splits; gm2Chain(src, fl);
          if (!gm2.splitLogged) { gm2.splitLogged = true; veyra::log::info("pushcore", std::format("grain merge FULL (P619g): the chain ran as {} submits (one per dispatch group)", gm2.splits - sp0 + 1)); } }
        imm->CSSetShader(gm2.warp.Get(), nullptr, 0); imm->CSSetConstantBuffers(0, 1, gmm.cb.GetAddressOf());   // the warp (gpuwarp's order)
        for (int n = 0; n < 2; ++n) {
            Gm2Tex& o = gm2Mk(W, H, R32); ID3D11ShaderResourceView* sv[7] = {nullptr, nullptr, nullptr, nullptr, nullptr, src[1 + n], fl[n]->s.Get()}; ID3D11UnorderedAccessView* uv[3] = {nullptr, nullptr, o.u.Get()};
            imm->CSSetShaderResources(0, kSrvSlots, sv); imm->CSSetUnorderedAccessViews(0, kPassUavs, uv, nullptr); imm->Dispatch(Groups(W), Groups(H), 1);
            imm->CSSetShaderResources(0, kSrvSlots, nul); imm->CSSetUnorderedAccessViews(0, kPassUavs, nuu, nullptr); warped[n] = o.s.Get();
        }
        ++gm2.runs;
        if (gm2.runs <= kLogFirst || s - 1 == 4)
            veyra::log::info("pushcore", gHave ? std::format("grain merge =2: GPU seeds (read back late: centre ring frame {}) t-1 {} {} (gap {:.4f}), t+1 {} {} (gap {:.4f}), tile pasted at frame {}",
                gFrame, gseed[0][0], gseed[0][1], ggap[0], gseed[1][0], gseed[1][1], ggap[1], s - 1) : std::format("grain merge =2: centre ring frame {}, GPU seeds not read back yet, tile pasted", s - 1));
    }
}

}  // namespace pushmpc::core
