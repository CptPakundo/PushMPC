// grain_merge.cpp: the grain stage's merge (grain.h): the ring of raw pictures, and the levels it merges with. What the merge does
// is the plan's (logic/picture/grain_plan.h), how Direct3D does it the executor's (grain_exec.h)
#include "engine/src/stages/grain.h"
#include "engine/src/stages/grain_passes.h"
#include "engine/src/PushCoreShaderBlobs.h"
#include "logic/picture/grain.h"   // the strength rule (GrainStrength x measured level)
#include "veyra/Log.h"
#include <algorithm>
#include <cstring>
#include <format>

namespace pushmpc::core {

namespace {
constexpr DWORD kWaitMs = 2000;   // for the card, before a count is read back (held_reads.h waits as long)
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
    if (const char* e = gmm.exec.shaders(device_->d11.Get(), hr)) return grainOff(e, hr);
    gmm.made = true;
    veyra::log::info("pushcore", std::format("grain merge: {} shaders from the core's own bytecode in {:.1f} ms", size_t(pm::grain::Shader::Count), std::chrono::duration<double, std::milli>(Clock::now() - t).count()));
    return true;
}
// the pictures, the plan and the read-backs for this surface and its visible part; the shaders stay
bool GrainStage::gmmMake(const D3D11_TEXTURE2D_DESC& sd, uint32_t vw, uint32_t vh) {
    if (!timer.ready()) timer.init(device_->d11.Get());   // without it: removed all the same, only not timed
    { GrainExec exec = std::move(gmm.exec); gmm = GmmState{}; gmm.exec = std::move(exec); gmm.made = true; }
    const bool nv = sd.Format == DXGI_FORMAT_NV12; const DXGI_FORMAT luma = nv ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16_UINT;   // the luma plane's view
    HRESULT hr = S_OK;
    if (const char* e = gmm.exec.make(device_->d11.Get(), pm::grain::MakePlan(vw, vh, nv ? pm::grain::kNv12 : pm::grain::kP010, putsBack()), hr)) return grainOff(e, hr);
    auto picture = [&](GrainExec::Held& h, UINT bind) {
        const D3D11_TEXTURE2D_DESC d{sd.Width, sd.Height, 1, 1, sd.Format, {1, 0}, D3D11_USAGE_DEFAULT, bind}; ComPtr<ID3D11Texture2D> t;
        D3D11_SHADER_RESOURCE_VIEW_DESC rv{}; rv.Format = luma; rv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; rv.Texture2D.MipLevels = 1;
        D3D11_UNORDERED_ACCESS_VIEW_DESC uv{}; uv.Format = luma; uv.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        if (SUCCEEDED(hr = device_->d11->CreateTexture2D(&d, nullptr, &t))) h.r = t;
        return SUCCEEDED(hr) && SUCCEEDED(hr = device_->d11->CreateShaderResourceView(t.Get(), &rv, &h.s)) && (!(bind & D3D11_BIND_UNORDERED_ACCESS) || SUCCEEDED(hr = device_->d11->CreateUnorderedAccessView(t.Get(), &uv, &h.u))); };
    for (auto& r : gmm.ring) if (!picture(r, D3D11_BIND_SHADER_RESOURCE)) return grainOff("ring picture", hr);
    if (!picture(gmm.shown, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS)) return grainOff("shown picture", hr);
    const D3D11_BUFFER_DESC count{sizeof(pm::grain::ShareWords), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
    if (gmm.exec.plan().share) for (Took& t : took) if (!t.words && FAILED(hr = device_->d11->CreateBuffer(&count, nullptr, &t.words))) return grainOff("share read-back", hr);
    if (gTestOptions.flags & PUSHCORE_TEST_GRAIN_LEVELS) { std::copy_n(gTestOptions.grainLevels, kBands, gmm.sd); gmm.sdPinned = true; }
    gmm.fmt = sd.Format; gmm.w = sd.Width; gmm.h = sd.Height; gmm.vw = vw; gmm.vh = vh;
    veyra::log::info("pushcore", std::format("grain merge on: {}x{} {} luma (texture {}x{}), levels {} {} {} {} {} {}, centre = the previous frame, neighbours {}", vw, vh, nv ? "NV12 (8-bit)" : "P010", sd.Width, sd.Height,
        gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5], gmm.exec.plan().aligned ? "aligned" : "as they are (no size the meter measures)"));
    return true;
}
// the meter's levels of the film (none yet, or a clean film: 0, the picture stays as it is); a test run's pinned ones win
bool GrainStage::gmmLevels() {
    if (gmm.sdPinned || !grainOn()) return false;
    const pushmpc::grainmeter::Film::Says film = meter_.Now(); std::copy_n(film.level, kBands, gmm.sd); gmm.likes = film.likes;
    const bool on = std::any_of(gmm.sd, gmm.sd + kBands, [](double v) { return v != 0; }), turned = int(on) != gmm.sdLogged;
    if (!turned && (!on || std::equal(gmm.sd, gmm.sd + kBands, gmm.sdLast))) return false;
    gmm.sdLogged = int(on); std::copy_n(gmm.sd, kBands, gmm.sdLast);
    veyra::log::info("pushcore", std::format("grain merge: levels {} (from the meter) {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g}",
        !turned ? "refined" : on ? "on" : "off (nothing measured yet, or a clean film)", gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5]));
    return true;
}
void GrainStage::shownAs(const PlayerContext::Held& player, int64_t pts) {
    if (!gmm.counted) return;
    Took& t = took[tookNext++ % kTook]; pushmpc::grainmeter::ref::Likes likes;
    if (gmm.sdPinned) { likes.across1 = gTestOptions.grainLikeness[0]; likes.down1 = gTestOptions.grainLikeness[1]; } else likes = gmm.likes;
    t.pts = pts; t.read = false; t.step = gmm.fmt == DXGI_FORMAT_NV12 ? pm::grain::kNv12.toCode : pm::grain::kP010.toCode; std::copy_n(gmm.mergedWith, kBands, t.sD);
    const int transfer = config_->stream.transfer;
    t.back = {{}, likes.across1, likes.down1, gmm.vw, gmm.vh, transfer == AVCOL_TRC_SMPTE2084 ? pm::grain::Light::Pq : transfer == AVCOL_TRC_ARIB_STD_B67 ? pm::grain::Light::Hlg : pm::grain::Light::Sdr};
    t.at = device_->value11 + 1;   // the signal that ends this hold
    player->CopyResource(t.words.Get(), gmm.exec.at(gmm.exec.plan().share));
}
pm::grain::Back GrainStage::back(int64_t film) {
    const auto t = std::find_if(took.begin(), took.end(), [&](const Took& x) { return x.pts == film; });
    if (t == took.end()) return {};
    if (!t->read) {
        (void)device_->reached11(t->at, kWaitMs);
        pm::grain::ShareWords words{};
        {
            const auto player = device_->player.held();
            if (D3D11_MAPPED_SUBRESOURCE m{}; SUCCEEDED(player->Map(t->words.Get(), 0, D3D11_MAP_READ, 0, &m))) { std::memcpy(&words, m.pData, sizeof words); player->Unmap(t->words.Get(), 0); t->read = true; }
        }
        if (t->read) pm::grain::Amounts(t->sD, words, t->step, t->back.amount);
    }
    return t->back;
}
void GrainStage::grainMergeRun(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, uint64_t seq, int64_t pts, uint32_t submitFlags, bool shownUsed) {
    gmm.merged = gmm.counted = false;
    for (Took& t : took) if (t.pts == pts) t.pts = INT64_MIN;   // seen again after a seek: what it took then is not what it takes now
    if (gmm.broken || (sd.Format != DXGI_FORMAT_P010 && sd.Format != DXGI_FORMAT_NV12) || !grainShaders()) return;
    const uint32_t vw = std::min<uint32_t>(sd.Width, quick_->active() ? *quickW_ : config_->stream.width), vh = std::min<uint32_t>(sd.Height, quick_->active() ? *quickH_ : config_->stream.height);
    if ((gmm.w != sd.Width || gmm.h != sd.Height || gmm.vw != vw || gmm.vh != vh || gmm.fmt != sd.Format || (gmm.exec.plan().share != 0) != putsBack()) && !gmmMake(sd, vw, vh)) return;
    if ((submitFlags & PUSHCORE_SUBMIT_DISCONTINUITY) && gmm.frames) {   // a seek / new segment: the ring starts again (frame 0 = this one)
        veyra::log::info("pushcore", std::format("grain merge: discontinuity after {} frame(s), the count starts again", gmm.frames));
        gmm.frames = 0;
    }
    const auto player = device_->player.held();
    player->CopySubresourceRegion(gmm.ring[gmm.frames % kTriplet].r.Get(), 0, 0, 0, 0, src, srcSub, nullptr);
    const uint64_t s = gmm.frames++;   // this frame; the centre is s - 1
    gmm.prevPts = pts;
    if (s < 2) return;
    const bool changed = gmmLevels();
    double st[kBands]; pm::grain::MergeStrength(gmm.sd, config_->settings.grainStrength, false, st);   // the merge's sD = GrainStrength x the meter's level
    pm::grain::MergeConsts c = pm::grain::MakeMergeConsts(st, vw, vh, gmm.fmt == DXGI_FORMAT_NV12 ? pm::grain::kNv12 : pm::grain::kP010);
    if (changed) veyra::log::info("pushcore", std::format("grain merge strength: scale {:.17g} level {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} {:.17g} | consts sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} | 3sD {:.9g} {:.9g} {:.9g} {:.9g} {:.9g} {:.9g}",
        pm::grain::StrengthOf(config_->settings.grainStrength), gmm.sd[0], gmm.sd[1], gmm.sd[2], gmm.sd[3], gmm.sd[4], gmm.sd[5],
        c.s2[0][3], c.s2[1][3], c.s2[2][3], c.s2[3][3], c.s2[4][3], c.s2[5][3], c.s2[0][2], c.s2[1][2], c.s2[2][2], c.s2[3][2], c.s2[4][2], c.s2[5][2]));
    const bool zero = std::all_of(st, st + kBands, [](double v) { return v == 0.0; });
    if (const int now = shownUsed ? 1 + int(!zero) : 0; now != gmm.workLogged) { gmm.workLogged = now; veyra::log::info("pushcore", std::format("grain merge work: shown {}, levels {} (centre {})",
        shownUsed ? (zero ? "passthrough copy" : "merged") : "skipped (unused: no hold)", zero ? "all 0" : "on", s - 1)); }
    if (!shownUsed) return;   // nobody waits for this centre
    const GrainExec::Work work = zero ? GrainExec::Work::Quiet : GrainExec::Work::Merge; const int span = zero ? -1 : timer.begin(player, seq);   // a plain copy is no removal's time
    {
        const KeepCs keep(player);
        gmm.exec.run(player, {&gmm.ring[(s - 2) % kTriplet], &gmm.ring[(s - 1) % kTriplet], &gmm.ring[s % kTriplet], &gmm.shown}, c, work);
    }
    timer.end(player, span);
    gmm.counted = work == GrainExec::Work::Merge && gmm.exec.plan().share; std::copy_n(st, kBands, gmm.mergedWith);
    gmm.merged = true;
}

}  // namespace pushmpc::core
