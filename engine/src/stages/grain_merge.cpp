// grain_merge.cpp: the grain stage's merge (grain.h): the ring of raw pictures, the levels it merges with and the cut counts it reads back. What the merge does
// is the plan's (logic/picture/grain_plan.h), how Direct3D does it the executor's (grain_exec.h)
#include "engine/src/stages/grain.h"
#include "engine/src/stages/grain_passes.h"
#include "engine/src/PushCoreShaderBlobs.h"
#include "logic/picture/grain.h"   // the strength rule (GrainStrength x measured level)
#include "veyra/Log.h"
#include <algorithm>
#include <format>

namespace pushmpc::core {

namespace {
struct KeepCs {   // the caller's compute state (the immediate context is the host's): every slot the plan's steps bind, put back at the end
    static constexpr UINT kT = GrainExec::kTextures, kU = GrainExec::kOutputs;
    ID3D11DeviceContext* c; ComPtr<ID3D11ComputeShader> cs; ComPtr<ID3D11Buffer> cb; ID3D11ShaderResourceView* srv[kT] = {}; ID3D11UnorderedAccessView* uav[kU] = {};
    explicit KeepCs(ID3D11DeviceContext* ctx) : c(ctx) { c->CSGetShader(&cs, nullptr, nullptr); c->CSGetConstantBuffers(0, 1, &cb); c->CSGetShaderResources(0, kT, srv); c->CSGetUnorderedAccessViews(0, kU, uav); }
    ~KeepCs() {
        c->CSSetShader(cs.Get(), nullptr, 0); c->CSSetConstantBuffers(0, 1, cb.GetAddressOf()); c->CSSetShaderResources(0, kT, srv); c->CSSetUnorderedAccessViews(0, kU, uav, nullptr);
        for (auto* v : srv) if (v) v->Release();
        for (auto* v : uav) if (v) v->Release();
    }
    KeepCs(const KeepCs&) = delete; KeepCs& operator=(const KeepCs&) = delete;
};
}  // namespace

void GrainStage::grainReset() {   // the stage as at open: at close, and when the setting goes off live
    meterReset();
    gmm = GmmState{}; grainWhy.clear(); took = {};
}
bool GrainStage::grainOff(const char* what, HRESULT hr) {
    gmm.broken = true; grainWhy = pushmpc::shaders::Failed(what, hr);
    veyra::log::warn("pushcore", "grain removal off: " + grainWhy); return false;
}
bool GrainStage::grainShaders() {
    if (gmm.broken || gmm.made) return !gmm.broken;
    const auto t = Clock::now(); HRESULT hr = S_OK;
    if (const char* e = gmm.exec.shaders(d11.Get(), hr)) return grainOff(e, hr);
    gmm.made = true;
    veyra::log::info("pushcore", std::format("grain merge: {} shaders from the core's own bytecode in {:.1f} ms", size_t(pm::grain::Shader::Count), std::chrono::duration<double, std::milli>(Clock::now() - t).count()));
    return true;
}
// the pictures, the plan and the read-backs for this surface and its visible part; the shaders stay
bool GrainStage::gmmMake(const D3D11_TEXTURE2D_DESC& sd, uint32_t vw, uint32_t vh) {
    if (!timer.ready()) timer.init(d11.Get());   // without it: removed all the same, only not timed
    { GrainExec exec = std::move(gmm.exec); gmm = GmmState{}; gmm.exec = std::move(exec); gmm.made = true; }
    const bool nv = sd.Format == DXGI_FORMAT_NV12; const DXGI_FORMAT luma = nv ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT;   // the luma plane's view
    HRESULT hr = S_OK;
    if (const char* e = gmm.exec.make(d11.Get(), pm::grain::MakePlan(vw, vh, nv ? pm::grain::kNv12 : pm::grain::kP010, putsBack()), hr)) return grainOff(e, hr);
    auto picture = [&](GrainExec::Held& h, UINT bind) {
        const D3D11_TEXTURE2D_DESC d{sd.Width, sd.Height, 1, 1, sd.Format, {1, 0}, D3D11_USAGE_DEFAULT, bind}; ComPtr<ID3D11Texture2D> t;
        D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = luma; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;
        D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = luma; uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        if (SUCCEEDED(hr = d11->CreateTexture2D(&d, nullptr, &t))) h.r = t;
        return SUCCEEDED(hr) && SUCCEEDED(hr = d11->CreateShaderResourceView(t.Get(), &rv, &h.s)) && (!(bind & D3D11_BIND_UNORDERED_ACCESS) || SUCCEEDED(hr = d11->CreateUnorderedAccessView(t.Get(), &uv, &h.u))); };
    for (auto& r : gmm.ring) if (!picture(r, D3D11_BIND_SHADER_RESOURCE)) return grainOff("ring picture", hr);
    if (!picture(gmm.shown, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS)) return grainOff("shown picture", hr);
    const D3D11_BUFFER_DESC back{sizeof(pm::grain::CutWords), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
    for (auto& r : gmm.cuts) if (FAILED(hr = d11->CreateBuffer(&back, nullptr, &r.words))) return grainOff("cut read-back", hr);
    const D3D11_BUFFER_DESC count{sizeof(pm::grain::ShareWords), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
    if (gmm.exec.plan().share) for (Took& t : took) if (!t.words && FAILED(hr = d11->CreateBuffer(&count, nullptr, &t.words))) return grainOff("share read-back", hr);
    if (gTestOptions.flags & PUSHCORE_TEST_GRAIN_LEVELS) { std::copy_n(gTestOptions.grainLevels, kBands, gmm.sd); gmm.sdPinned = true; }
    gmm.fmt = sd.Format; gmm.w = sd.Width; gmm.h = sd.Height; gmm.vw = vw; gmm.vh = vh;
    veyra::log::info("pushcore", std::format("grain merge on: {}x{} {} luma (texture {}x{}), levels {} {} {} {} {} {}, centre = the previous frame, neighbours {}", vw, vh, nv ? "NV12 (8-bit)" : "P010", sd.Width, sd.Height,
        gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5], gmm.exec.plan().aligned ? "aligned" : "as they are (no size the meter measures)"));
    return true;
}
// the meter's levels of the current scene (none yet, or a clean scene: 0, the picture stays as it is); a test run's pinned ones win
bool GrainStage::gmmLevels() {
    if (gmm.sdPinned || !grainOn()) return false;
    const bool on = meterLevels(gmm.sd), turned = int(on) != gmm.sdLogged;
    if (!turned && (!on || std::equal(gmm.sd, gmm.sd + kBands, gmm.sdLast))) return false;
    gmm.sdLogged = int(on); std::copy_n(gmm.sd, kBands, gmm.sdLast);
    veyra::log::info("pushcore", std::format("grain merge: shot {} levels {} (from the meter) {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g}", meterShot(),
        !turned ? "refined" : on ? "on" : "off (no table for this shot yet / abstain / clean)", gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
    return true;
}
// earlier centres' cut counts, oldest first, never waiting: the scene clock counts what begins a scene (from the card's own count, so one that was never read is not lost)
void GrainStage::cutRead(uint64_t s) {
    for (size_t j = 0; j < std::size(gmm.cuts); ++j) { CutBack& r = gmm.cuts[(gmm.cutNext + j) % std::size(gmm.cuts)]; D3D11_MAPPED_SUBRESOURCE m{};
        if (r.centre < 0 || FAILED(imm->Map(r.words.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) continue;
        const auto u = *static_cast<const pm::grain::CutWords*>(m.pData); imm->Unmap(r.words.Get(), 0);
        const bool f0 = pm::grain::CutTrip(u.active, u.before), f1 = pm::grain::CutTrip(u.active, u.after);
        if (u.starts > gmm.epSeen) { meterCuts(u.starts - gmm.epSeen); gmm.epSeen = u.starts; }
        if (f0) veyra::log::info("pushcore", std::format("grain merge cut: centre {} active {} changed_w0 {} changed_w1 {} trip_w0 {} trip_w1 {} passthrough {} lag {} mergeCuts {} epoch {} host {} gated {}",
            r.centre, u.active, u.before, u.after, int(f0), int(f1), int(f0 || f1), s - 1 - uint64_t(r.centre), meterCuts(), u.starts, r.host, int(r.gated && u.starts != r.host)));
        r.centre = -1; }
}
void GrainStage::cutCopy(uint64_t s, const pm::grain::MergeConsts& c) {   // this centre's counts into the read-backs: the scene clock needs every centre's
    CutBack& r = gmm.cuts[gmm.cutNext]; gmm.cutNext = (gmm.cutNext + 1) % std::size(gmm.cuts);
    if (r.centre >= 0) veyra::log::info("pushcore", std::format("grain merge cut: centre {} not read back (ring full), {} dropped", r.centre, ++gmm.cutDropped));
    imm->CopyResource(r.words.Get(), gmm.exec.at(gmm.exec.plan().cut)); r.centre = int64_t(s - 1); r.host = c.epHost; r.gated = c.epOn != 0;
}
void GrainStage::shownAs(int64_t pts) {
    if (!gmm.counted) return;
    Took& t = took[tookNext++ % kTook]; pushmpc::grainmeter::ref::Likes likes;
    if (gmm.sdPinned) { likes.across1 = gTestOptions.grainLikeness[0]; likes.down1 = gTestOptions.grainLikeness[1]; } else meter_.Coarse(likes);
    t.pts = pts; t.read = false; t.step = gmm.fmt == DXGI_FORMAT_NV12 ? pm::grain::kNv12.toCode : pm::grain::kP010.toCode; std::copy_n(gmm.sd, kBands, t.level);
    const int transfer = config_->stream.transfer;
    t.back = {{}, likes.across1, likes.down1, gmm.vw, gmm.vh, transfer == AVCOL_TRC_SMPTE2084 ? pm::grain::Light::Pq : transfer == AVCOL_TRC_ARIB_STD_B67 ? pm::grain::Light::Hlg : pm::grain::Light::Sdr};
    imm->CopyResource(t.words.Get(), gmm.exec.at(gmm.exec.plan().share));
}
pm::grain::Back GrainStage::back(int64_t film) {
    const auto t = std::find_if(took.begin(), took.end(), [&](const Took& x) { return x.pts == film; });
    if (t == took.end()) return {};
    if (D3D11_MAPPED_SUBRESOURCE m{}; !t->read && SUCCEEDED(imm->Map(t->words.Get(), 0, D3D11_MAP_READ, 0, &m))) {
        pm::grain::Amounts(t->level, *static_cast<const pm::grain::ShareWords*>(m.pData), t->step, t->back.amount); imm->Unmap(t->words.Get(), 0); t->read = true;
    }
    return t->back;
}
void GrainStage::grainMergeRun(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, uint64_t seq, int64_t pts, uint32_t submitFlags, bool shownUsed) {
    gmm.merged = gmm.counted = false;
    for (Took& t : took) if (t.pts == pts) t.pts = INT64_MIN;   // seen again after a seek: what it took then is not what it takes now
    if (gmm.broken || (sd.Format != DXGI_FORMAT_P010 && sd.Format != DXGI_FORMAT_NV12) || !grainShaders()) return;
    const uint32_t vw = std::min<uint32_t>(sd.Width, quick_->active() ? *quickW_ : config_->stream.width), vh = std::min<uint32_t>(sd.Height, quick_->active() ? *quickH_ : config_->stream.height);
    if ((gmm.w != sd.Width || gmm.h != sd.Height || gmm.vw != vw || gmm.vh != vh || gmm.fmt != sd.Format || (gmm.exec.plan().share != 0) != putsBack()) && !gmmMake(sd, vw, vh)) return;
    if ((submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) && gmm.frames) {   // a seek / new segment: the ring and the cut count start again (frame 0 = this one), nothing from before feeds the clock
        veyra::log::info("pushcore", std::format("grain merge: discontinuity after {} frame(s), the count starts again", gmm.frames));
        gmm.frames = 0; gmm.epSeen = gmm.epConsumed = 0; for (auto& r : gmm.cuts) r.centre = -1;
        gmm.exec.clear(imm.Get(), gmm.exec.plan().cut, sizeof(pm::grain::CutWords) / sizeof(uint32_t));
    }
    imm->CopySubresourceRegion(gmm.ring[gmm.frames % kTriplet].r.Get(), 0, 0, 0, 0, src, srcSub, nullptr);
    const uint64_t s = gmm.frames++;   // this frame; the centre is s - 1
    gmm.prevPts = pts;
    if (s < 2) return;
    const bool changed = gmmLevels();
    double st[kBands]; pm::grain::MergeStrength(gmm.sd, config_->settings.grainStrength, false, st);   // the merge's sD = GrainStrength x the meter's level
    pm::grain::MergeConsts c = pm::grain::MakeMergeConsts(st, vw, vh, gmm.fmt == DXGI_FORMAT_NV12 ? pm::grain::kNv12 : pm::grain::kP010);
    if (changed) veyra::log::info("pushcore", std::format("grain merge strength: shot {} scale {:.17g} level {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} | consts sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} | 3sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
        meterShot(), pm::grain::StrengthOf(config_->settings.grainStrength), gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5],
        c.s2[0][3], c.s2[1][3], c.s2[2][3], c.s2[3][3], c.s2[4][3], c.s2[5][3], c.s2[0][2], c.s2[1][2], c.s2[2][2], c.s2[3][2], c.s2[4][2], c.s2[5][2]));
    c.epHost = gmm.epConsumed; c.epOn = !gmm.sdPinned && grainOn();   // the meter's levels belong to a scene; pinned ones to every one
    cutRead(s);
    const bool zero = std::all_of(st, st + kBands, [](double v) { return v == 0.0; });
    const GrainExec::Work work = !shownUsed ? GrainExec::Work::Watch : zero ? GrainExec::Work::Quiet : GrainExec::Work::Merge;
    const int span = work == GrainExec::Work::Watch ? -1 : timer.begin(imm.Get(), seq);   // one that nobody waits for is no removal: its time would teach a cheaper one
    {
        const KeepCs keep(imm.Get());
        gmm.exec.run(imm.Get(), {&gmm.ring[(s - 2) % kTriplet], &gmm.ring[(s - 1) % kTriplet], &gmm.ring[s % kTriplet], &gmm.shown}, c, work);
    }
    cutCopy(s, c);
    timer.end(imm.Get(), span);
    gmm.counted = work == GrainExec::Work::Merge && gmm.exec.plan().share;
    if (int(work) != gmm.workLogged) { gmm.workLogged = int(work); veyra::log::info("pushcore", std::format("grain merge work: shown {}, levels {} (centre {})",
        shownUsed ? (zero ? "passthrough copy" : "merged") : "skipped (unused: no hold)", zero ? "all 0" : "on", s - 1)); }
    gmm.merged = shownUsed;
}

}  // namespace pushmpc::core
