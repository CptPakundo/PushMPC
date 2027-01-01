// pm_pushcore.dll: pushcore for the VLC module (see pm_pushcore.h). MSVC; reuses vsplugin's CoreHost and the filter's
// Auto rules.
#include "pm_pushcore.h"
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "corehost.h"
#include "autopick.h"
#include "vslog.h"
#include "d3d11_built.h"   // the core's curve stage as bytecode (generated, engine/shaders/d3d11.cmake)
#include "pm_stand_pass.h"
#include "pm_enlarged_store.h"   // the enlarged pictures for an output that draws them (pm_enlarged.h)
#include "pm_enlarged_ask.h"
#include "../../../logic/auto/anime_switch.h"   // SwitchDue
#include "status_give.h"   // pm_pc_status's body
#include "../../../engine/include/pushmpc/pm_data_root.h"   // the data root
#include "../../../platform/os/short_wait.h"
#include "../../../platform/store/system_store.h"   // the one Enable gate (pm::store::Enabled)
#include "../../../platform/display/hdr_host.h"   // ScreenLight: the light of the window's screen
#include "../../../platform/display/vrr_active.h"   // ProcessPlayerWindow
#include "../../mpv/engine/d3d11_content.h"   // ContentDetect on the GPU (measure: the zero-copy textures)

using namespace pmvs;

// the engine module's log (ContentDetect's tap and its detector thread) goes into the host's
namespace pme { void Log(const std::string& line) { pmvs::Log(line); } }   // they begin with "content: "

// ---- zero copy: pushcore's RGB output -> NV12 / P010 on the player's device (two pixel-shader passes into the luma
// and chroma planes of a texture of ours, then a copy into the player's texture slice), in a device context state of
// our own so the player's pipeline state stays as it was. Same matrix and rounding as CoreHost's 4:2:0 readback.
static const char kZcHlsl[] = R"(
Texture2D<float4> src : register(t0);
cbuffer C : register(b0) { float kr; float kb; float black; float luma; float mid; float chroma; float maxCode; float outDiv; uint w; uint h; uint sw; uint sh; };
)" PM_FIT_HLSL R"(struct V { float4 pos : SV_Position; };
V vs(uint id : SV_VertexID)
{
    V o;
    const float2 t = float2((id << 1) & 2, id & 2);
    o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float3 Px(int2 p) { return Fit(min(p, int2(w - 1, h - 1))); }
float Y(float3 c) { return kr * c.r + (1.0 - kr - kb) * c.g + kb * c.b; }
float psY(V i) : SV_Target
{
    const float y = Y(Px(int2(i.pos.xy)));
    return clamp(round(black + luma * y), 0, maxCode) / outDiv;
}
float2 psUV(V i) : SV_Target
{
    const int2 p = int2(i.pos.xy) * 2;
    float cb = 0, cr = 0;
    [unroll] for (int j = 0; j < 2; ++j) [unroll] for (int k = 0; k < 2; ++k) {
        const float3 c = Px(p + int2(k, j));
        const float y = Y(c);
        cb += (c.b - y) / (2.0 * (1.0 - kb));
        cr += (c.r - y) / (2.0 * (1.0 - kr));
    }
    return float2(clamp(round(mid + chroma * cb * 0.25), 0, maxCode),
                  clamp(round(mid + chroma * cr * 0.25), 0, maxCode)) / outDiv;
}
)";
struct ZcNumbers { float kr, kb, black, luma, mid, chroma, maxCode, outDiv; uint32_t w, h, sw, sh; };   // the shader's C

struct Zc {
    ComPtr<ID3D11DeviceContext> ctx;   // the device's own: a picture can stand in after another instance took the core over
    pmpc::OwnState state;
    pmpc::StandPass stand;           // a picture that stands in for one of the core's gets the core's last steps, each made once (StandFor)
    struct Part { bool tried = false, made = false; std::string why; } standAll, standCurve, standSeen;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> psY, psUV;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11Texture2D> mid;     // NV12 / P010, render target
    ComPtr<ID3D11RenderTargetView> rtvY, rtvUV;
    std::map<ID3D11Texture2D*, ComPtr<ID3D11ShaderResourceView>> srv;
    DXGI_FORMAT fmt = DXGI_FORMAT_NV12;
    // the frame being submitted, and where generated frames go during a poll
    ID3D11Texture2D* curTex = nullptr; uint32_t curSlice = 0;
    pm_pc_dest_tex_fn dest = nullptr;
    pmpc::EnlargedStore enlarged;
};

struct pm_pc {
    uint64_t token = 0;
    const uint64_t film = [] { static std::atomic<uint64_t> n{ 0 }; return ++n; }();   // its number among this player's
    uint32_t w = 0, h = 0;           // source size
    uint32_t ow = 0, oh = 0;         // output size (the source's unless pushcore's upscaler runs)
    int bits = 8, outBits = 8;       // the source's depth, the handed out pictures'
    bool outHdr = false;             // they are HDR10
    pm::YuvColour outAs;             // their matrix and range (logic/picture/out_yuv.h)
    int k = 1;
    // real frames come out of pushcore too: the caller asked (ABI 3: sr, real_out), or leaves it open and a look on each picture runs
    bool ownWork() const { return Enlarges(ps) || ps.nr || ps.deband || ps.heldFrames || ps.grainRemoval || ps.videoHdr || (ps.extMask & PUSHCORE_EXT_SDR_CURVE)
        || ((ps.extMask & PUSHCORE_EXT_COLOUR_VISION) && (pm::CoreStages(CoreHost::Get().Number()) & pm::settings::kStage_vision)); }   // it changes the real pictures too, beside the upscaler a caller asked for
    bool realOut() const { return cfg.real_out == PM_PC_AUTO ? ownWork() : cfg.real_out != 0; }
    // the player's output draws enlarged pictures beside those of the film's own size (pm_enlarged.h); the caller itself has the core for that size alone (cfg.sr 0)
    bool Enlarges(const pm::PlanSettings& p) const { return !cfg.sr && p.sr; }
    bool recoloured = false;         // its pictures leave the core with Colour vision assist (Recoloured)
    pmpc::EnlargedAsk ask;           // what the player's output wants of them, and whether that is news
    // the source frame handed to CoreHost::Submit through its source callback
    PlaneView cur;
    // generated frames land in a buffer of ours first (CoreHost allocates before it knows the frame), then go out
    std::vector<uint8_t> buf[4];
    size_t bufNext = 0;
    pm_pc_dest_fn dest = nullptr;
    pm_pc_done_fn done = nullptr;
    void* user = nullptr;
    int handed = 0;
    std::string describe, said;   // said: pm_pc_describe's, with the upscalers lost since
    std::string refused;             // why the last change while pictures play was not made, "" = it was or is under way
    Zc* zc = nullptr;                // zero copy (pm_pc_open_d3d11)
    // Auto's inputs, kept for pm_pc_update (the measured class changes, the anime model is switched)
    pm_pc_cfg cfg{};                 // the open's, as ABI 3
    pm::Settings s;
    pm::Source src;
    pm::Display real, disp;
    pm::display::OutputLuminance light;   // of the window's screen, read where SDR to HDR may run
    pm::Costs costs;
    pm::Gpu g;
    CoreKey key;                     // the stream (settings filled per acquire)
    PushCoreStreamInfo si{};
    pm::PlanSettings ps{};           // what pushcore runs
    pm::SourcePace pace;             // the file's cadences and the count of the pair ending at the next push (pm_pc_pair)
    uint32_t pairK = 0;
    bool asks = false;               // the caller asks for each pair's count (pm_pc_pair): the count may change while the film plays
    pm::Choice c;
    // a change while pictures play (Apply): s, ps, c and cfg are what was asked for; until its graph takes over, runs is what still plays
    pm::PlanSettings runs{};
    bool pending = false, news = false;   // news: one ended since the caller last asked for a pair's count
    uint64_t pushed = 0;             // pictures since the open or the last seek: none = a change goes in place, nothing plays
    std::optional<pm_pc_cfg> later;  // asked for while another change was under way, or not possible beside the running graph: then in place at a seek
    pm::PlanSettings laterPs{};      // ... its plan: what the answers tell of
    bool lower = false;              // ... the reopen at the drawn verdict: its frame generation step never above what runs
    bool atSeek = false, stale = false;   // stale: the views of the old graph's pictures go once it is done
    SettingsWatch watch;             // the user's own changes
    int updates = 0;
    int userChanges = 0; bool toldUser = false;   // the user's changes so far; the caller reads them (pm_pc_info.user_changes)
    pm::step::PlayingFilm plays;     // what happened to the film since Auto last decided, and what it gave up because it was late:
    bool told = false;               // ... where the caller tells which pictures came (pm_pc_came); else pm_pc_cfg.most is its limit
    bool reopened = false;           // pm_pc_reopen_drawn ran once (P431: also for an sr 1 open without the anime upscaler)
    int testOpenMaxK = 0;            // P427 test hook (PUSHMPC_TEST_PC_OPEN_MAX_K, WARP only): the open's multiplier capped
    // measure: ContentDetect on the textures pushed (zero copy)
    std::unique_ptr<pme::ContentTap> cdTap;
    pme::D3D11ContentTap cdGpu;
    int cdState = 0;                 // 0 not set up, 1 running, -1 failed
    int measuredClass = 0, measuredCg = 0;
    // pm_pc_measure_open: ContentDetect alone, on the caller's device and immediate context (no core taken)
    bool measureOnly = false;
    ComPtr<ID3D11DeviceContext> mctx;
    pm::PlayerLock mlock;
};

static void SetErr(char* err, size_t n, const std::string& s) { if (err && n) { strncpy_s(err, n, s.c_str(), _TRUNCATE); } }

static void Say(const pm_pc_cfg& cfg, const std::string& line);
// what a picture that stands in needs: always, for the curve, for Colour vision assist. Made with the set-up where the core's pictures have it by then, else with the first that needs it,
// w x h: the size handed out. What cannot be made is said once and not tried again with every picture. false: there is no such picture, e says why; without the assist's part there is one, in its own colours
static bool StandFor(Zc& z, const pm_pc& pc, ID3D11Device* dev, uint32_t w, uint32_t h, bool curve, bool seen, std::string& e)
{
    using namespace pushmpc::shaders::built;
    const auto have = [&](Zc::Part& p, auto&& make) {
        if (!std::exchange(p.tried, true) && !(p.made = make(p.why))) Say(pc.cfg, "a picture that stands in for one of the core's: " + p.why + " could not be made");
        return p.made; };
    if (!have(z.standAll, [&](std::string& why) { return z.stand.Make(dev, pc.w, pc.h, pc.bits > 8, w, h, why); })) { e = z.standAll.why; return false; }
    if (curve && !have(z.standCurve, [&](std::string& why) { return z.stand.MakeCurve(dev, { CS_SdrCurve.code, CS_SdrCurve.size }, { CS_SdrCurveSums.code, CS_SdrCurveSums.size }, why); })) { e = z.standCurve.why; return false; }
    if (seen) (void)have(z.standSeen, [&](std::string& why) { const bool ok = z.stand.MakeVision(dev, { CS_SeenApart.code, CS_SeenApart.size }, why); if (ok) Say(pc.cfg, "a picture that stands in gets Colour vision assist too"); return ok; });
    return true;
}
static bool ZcSetup(Zc& z, const pm_pc& pc, ID3D11Device* dev, uint32_t w, uint32_t h, std::string& e)
{
    const bool tenBit = pc.outBits > 8;
    z.fmt = tenBit ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    UINT support = 0;
    if (FAILED(dev->CheckFormatSupport(z.fmt, &support)) || !(support & D3D11_FORMAT_SUPPORT_RENDER_TARGET)) {
        e = std::format("this device cannot render into {}", tenBit ? "P010" : "NV12"); return false;
    }
    if (!z.state.Make(dev, e)) return false;
    dev->GetImmediateContext(&z.ctx);
    HRESULT hr = S_OK;
    auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& code) {
        ComPtr<ID3DBlob> errs;
        hr = D3DCompile(kZcHlsl, sizeof(kZcHlsl) - 1, "pm_zc", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errs);
        if (FAILED(hr)) e = std::format("{}: {}", entry, errs ? static_cast<const char*>(errs->GetBufferPointer()) : "D3DCompile failed");
        return SUCCEEDED(hr);
    };
    ComPtr<ID3DBlob> cv, cy, cuv;
    if (!compile("vs", "vs_4_0", cv) || !compile("psY", "ps_4_0", cy) || !compile("psUV", "ps_4_0", cuv)) return false;
    hr = dev->CreateVertexShader(cv->GetBufferPointer(), cv->GetBufferSize(), nullptr, &z.vs);
    if (SUCCEEDED(hr)) hr = dev->CreatePixelShader(cy->GetBufferPointer(), cy->GetBufferSize(), nullptr, &z.psY);
    if (SUCCEEDED(hr)) hr = dev->CreatePixelShader(cuv->GetBufferPointer(), cuv->GetBufferSize(), nullptr, &z.psUV);
    if (SUCCEEDED(hr)) { D3D11_BUFFER_DESC b = { sizeof(ZcNumbers), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 }; hr = dev->CreateBuffer(&b, nullptr, &z.cb); }
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = z.fmt; d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (SUCCEEDED(hr)) hr = dev->CreateTexture2D(&d, nullptr, &z.mid);
    D3D11_RENDER_TARGET_VIEW_DESC rd = {};
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    rd.Format = tenBit ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;       // the luma plane
    if (SUCCEEDED(hr)) hr = dev->CreateRenderTargetView(z.mid.Get(), &rd, &z.rtvY);
    rd.Format = tenBit ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;  // the chroma plane
    if (SUCCEEDED(hr)) hr = dev->CreateRenderTargetView(z.mid.Get(), &rd, &z.rtvUV);
    if (FAILED(hr)) { e = std::format("zero-copy objects (0x{:08X})", uint32_t(hr)); return false; }
    const bool curve = pc.outHdr && !pc.src.hdr, seen = CoreHost::Get().OutInfo().recoloured != 0;   // the core this set-up is for runs: its own word, not what was asked
    return !(curve || seen) || StandFor(z, pc, dev, w, h, curve, seen, e) || !curve;
}

static constexpr UINT kTriangle = 3;   // one that covers the target
// an R'G'B' picture of that size -> the two planes of a 4:2:0 one, in the matrix and range of the pictures handed out
static bool ZcDraw(const pm_pc* pc, ID3D11ShaderResourceView* from, pm::Extent size, ID3D11RenderTargetView* luma, ID3D11RenderTargetView* chroma, pm::Extent to, std::string& e)
{
    Zc& z = *pc->zc;
    ID3D11DeviceContext* ctx = z.ctx.Get();
    const bool ten = z.fmt == DXGI_FORMAT_P010;
    const pm::LumaShare share = pm::LumaShareOf(pc->outAs.matrix);
    const pm::YuvCodes codes = pm::CodesOf(pc->outAs.range, ten ? 10 : 8);
    const ZcNumbers cbv = { share.r, share.b, codes.black, codes.luma, codes.mid, codes.chroma, codes.most, ten ? 65535.0f / 64.0f : 255.0f, to.w, to.h, size.w, size.h };
    const pmpc::OwnState::In own(z.state, ctx);
    if (!own.ok) { e = "no ID3D11DeviceContext1"; return false; }
    ctx->UpdateSubresource(z.cb.Get(), 0, nullptr, &cbv, 0, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(z.vs.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[1] = { from };
    ID3D11Buffer* cbs[1] = { z.cb.Get() };
    ctx->PSSetShaderResources(0, 1, srvs);
    ctx->PSSetConstantBuffers(0, 1, cbs);
    D3D11_VIEWPORT vp = { 0, 0, float(to.w), float(to.h), 0, 1 };
    ctx->OMSetRenderTargets(1, &luma, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->PSSetShader(z.psY.Get(), nullptr, 0);
    ctx->Draw(kTriangle, 0);
    vp.Width = float(to.w / 2); vp.Height = float(to.h / 2);
    ctx->OMSetRenderTargets(1, &chroma, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->PSSetShader(z.psUV.Get(), nullptr, 0);
    ctx->Draw(kTriangle, 0);
    ID3D11ShaderResourceView* none[1] = {};
    ctx->PSSetShaderResources(0, 1, none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    return true;
}
// ... -> the caller's texture slice, at the output size. An enlarged picture that hung there was another picture's
static bool ZcInto(const pm_pc* pc, ID3D11ShaderResourceView* from, pm::Extent size, ID3D11Texture2D* dst, uint32_t slice, std::string& e)
{
    Zc& z = *pc->zc;
    D3D11_TEXTURE2D_DESC dd = {};
    dst->GetDesc(&dd);
    if (dd.Format != z.fmt || dd.Width < pc->ow || dd.Height < pc->oh || slice >= dd.ArraySize) {
        e = std::format("destination texture {}x{} format {} slice {} does not fit", dd.Width, dd.Height, uint32_t(dd.Format), slice);
        return false;
    }
    pm_enlarged_drop(dst);
    if (!ZcDraw(pc, from, size, z.rtvY.Get(), z.rtvUV.Get(), { pc->ow, pc->oh }, e)) return false;
    const D3D11_BOX box = { 0, 0, 0, pc->ow & ~1u, pc->oh & ~1u, 1 };
    z.ctx->CopySubresourceRegion(dst, D3D11CalcSubresource(0, slice, dd.MipLevels), 0, 0, 0, z.mid.Get(), 0, &box);
    return true;
}

// the card's memory as the store of enlarged pictures asks for it. Test hook (WARP only): PUSHMPC_TEST_PC_ROOM_MB says what is free
static pmpc::EnlargedStore::Room RoomOf(const pm_pc* pc)
{
    return [warp = pc->cfg.warp == 1, dev = CoreHost::Get().Device()](uint64_t& budget, uint64_t& usage) {
        const std::wstring mb = warp ? pm_env_wstr(L"PUSHMPC_TEST_PC_ROOM_MB") : std::wstring();
        if (!mb.empty()) { constexpr uint64_t kMb = 1048576; budget = uint64_t(_wtoi(mb.c_str())) * kMb + pm::kVideoMemoryLeft; usage = 0; return true; }
        return pm::VideoMemoryOfDevice(dev, budget, usage);
    };
}
// the core's picture is larger than the film's: at its own size it goes to the output on the texture the ordinary one lies in, where that takes one
static void HangEnlarged(pm_pc* pc, ID3D11ShaderResourceView* from, pm::Extent size, ID3D11Texture2D* on)
{
    Zc& z = *pc->zc;
    if (!pc->ask.Wanted() || !pmpc::EnlargedMarked(on)) return;
    size = { size.w & ~1u, size.h & ~1u };
    z.enlarged.Open(CoreHost::Get().Device(), { size.w, size.h, pc->outBits, pc->outAs.matrix, pc->outAs.range }, RoomOf(pc));
    constexpr int kUnseen = 72; constexpr double kUnseenS = 3;   // a seek or a late film drops some; so many in a row, for so long: a filter of the player's own stands behind, and the output draws that one's
    const bool drawn = z.enlarged.Unseen() < kUnseen || z.enlarged.UnseenS() < kUnseenS;
    std::string e;
    const auto p = drawn ? z.enlarged.Take() : nullptr;
    if (p && ZcDraw(pc, from, size, p->rtv[0].Get(), p->rtv[1].Get(), size, e)) { on->SetPrivateDataInterface(PM_ENLARGED_PICTURE, p.Get()); return; }
    pc->ask.NoMore();   // one change on the screen, not one with every picture that finds none
    const std::string why = drawn ? std::format("no room on the card for one more enlarged picture of {}x{}, {} are on their way{}", size.w, size.h, z.enlarged.OnTheirWay(), e.empty() ? std::string() : " (" + e + ")")
                                  : std::string("nobody draws the enlarged pictures (a picture filter of the player's own is on)");
    z.enlarged.Close();   // what is on its way ends with who shows it
    Say(pc->cfg, why + ": the player's output enlarges the film from here, until a setting changes");
}

// one pushcore frame -> the player's texture slice (generated frames; real ones too with realOut, else they are the
// player's own pictures)
static bool ZcOut(pm_pc* pc, const PushCoreFrame& fr, std::string& e)
{
    Zc& z = *pc->zc;
    if ((fr.kind != PUSHCORE_FRAME_GENERATED && !pc->realOut()) || !z.dest) return false;
    const pm_pc_tex* t = z.dest(pc->user, fr.pts100ns);
    if (!t || !t->texture) return false;
    auto* dst = static_cast<ID3D11Texture2D*>(t->texture);
    CoreHost& host = CoreHost::Get();
    const auto mine = host.Mine();
    if (fr.readyFence) {
        if (!host.Context4()) { e = "pushcore hands out fences and this device has no ID3D11DeviceContext4"; return false; }
        host.Context4()->Wait(fr.readyFence, fr.readyValue);
    }
    auto& srv = z.srv[fr.texture];
    if (!srv) {
        D3D11_TEXTURE2D_DESC td = {};
        fr.texture->GetDesc(&td);
        D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
        sd.Format = td.Format == DXGI_FORMAT_R10G10B10A2_TYPELESS ? DXGI_FORMAT_R10G10B10A2_UNORM :
                    td.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS ? DXGI_FORMAT_R8G8B8A8_UNORM :
                    td.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ? DXGI_FORMAT_B8G8R8A8_UNORM : td.Format;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
        const HRESULT hr = host.Device()->CreateShaderResourceView(fr.texture, &sd, &srv);
        if (FAILED(hr)) { z.srv.erase(fr.texture); e = std::format("pushcore's output cannot be read by a shader (0x{:08X})", uint32_t(hr)); return false; }
    }
    const pm::Extent made = { fr.width ? fr.width : pc->ow, fr.height ? fr.height : pc->oh };
    if (!ZcInto(pc, srv.Get(), made, dst, t->slice, e)) return false;
    if (!pc->cfg.sr && (made.w > pc->ow || made.h > pc->oh)) HangEnlarged(pc, srv.Get(), made, dst);
    pc->handed++;
    if (pc->done) pc->done(pc->user, fr.pts100ns);
    return true;
}

// the caller's pm_pc_cfg as ABI 3: an ABI 2 struct ends at fullscreen (the ABI 3 fields then take their defaults, which
// behave as ABI 2 did); an ABI 3 struct says its own size (a later ABI's appended fields are not read)
static bool ReadCfg(const pm_pc_cfg* in, pm_pc_cfg& out, std::string& e)
{
    out = pm_pc_cfg{};
    if (!in || in->abi < PM_PC_ABI_MIN) { e = "pm_pushcore: ABI mismatch"; return false; }
    if (in->abi == 2) {
        memcpy(&out, in, offsetof(pm_pc_cfg, struct_size));
    } else {
        // ABI 3 as first shipped ends at measure; fields appended after it (hud_lock) are read when the caller has them
        constexpr size_t kAbi3 = offsetof(pm_pc_cfg, hud_lock);
        if (in->struct_size < kAbi3) { e = std::format("pm_pushcore: ABI {} with a {}-byte configuration (at least {})", in->abi, in->struct_size, kAbi3); return false; }
        memcpy(&out, in, std::min<size_t>(in->struct_size, sizeof(pm_pc_cfg)));
    }
    out.abi = PM_PC_ABI; out.struct_size = sizeof(pm_pc_cfg);
    if (in->abi == 2) {
        out.sr = 0; out.out_width = out.out_height = 0; out.anime_model = PM_PC_ANIME_NONE;
        out.content_class = 0; out.content_cg = 0; out.held_frames = 0; out.deband = 0; out.real_out = 0; out.held_wait = 0;
        out.measure = 0;
    }
    if (out.sr && (out.out_width < 16 || out.out_height < 16)) { e = "pm_pushcore: sr without an output size"; return false; }
    if (out.sr) out.real_out = 1;   // every picture is pushcore's at the output size
    return true;
}

// pushcore's upscaler target box that holds w x h (1440p, 4K, 5K: PUSHCORE_SR_TARGET_*); the output is the source fitted
// into it, the shape kept
static pm::UpscaleTarget TargetFor(uint32_t w, uint32_t h)
{
    return w <= 2560 && h <= 1440 ? pm::UpscaleTarget::P1440 : w <= 3840 && h <= 2160 ? pm::UpscaleTarget::K4 : pm::UpscaleTarget::K5;
}
// the route this configuration runs (data: schema/settings.json routes) and the user's settings as it sees them: the route's fixed
// words, and with the upscaler the caller's output size as the target. A reopen can turn the upscaler on (pm_pc_reopen_drawn)
// enlarged: planned with the upscaler for a player that takes the film's own size, its output the enlarged pictures (Wishes)
static pm::RouteId RouteOf(const pm_pc_cfg& cfg, bool enlarged = false) { return cfg.player == PM_PC_PLAYER_KODI ? pm::kRoutePcKodi : cfg.sr && !enlarged ? pm::kRoutePcBridgeSr : pm::kRoutePcBridgeFg; }
// the stages of that route this stream asks the core for: without an output size no upscaler. And those of them that run, which the plan counts: a core that is too old for one is asked all the
// same, and its word on the pictures that leave tells the app (live.h CoreFacts)
static unsigned AskedOf(const pm_pc_cfg& cfg, bool enlarged = false) { return pm::kRoutes[RouteOf(cfg, enlarged)].stages & ~(cfg.sr ? 0u : unsigned(pm::settings::kStage_sr)); }
static unsigned StagesOf(const pm_pc_cfg& cfg, bool enlarged = false) { return pm::StagesWith(RouteOf(cfg, enlarged), CoreHost::Get().Number()) & AskedOf(cfg, enlarged); }
// a line of one stream in the host's log, under its route's name
static void Say(const pm_pc_cfg& cfg, const std::string& line) { Log(std::string(pm::kRoutes[RouteOf(cfg)].label) + ": " + line); }
// what the caller answers for its player (schema/settings.json answers): HDR10 pictures need the real ones to be pushcore's too
static unsigned AnswersOf(const pm_pc_cfg& cfg) { return cfg.shows_hdr10 && cfg.real_out != 0 ? pm::settings::kAnswer_hdr10 : 0u; }
static pm::Settings ViewOf(const pm_pc* pc, const pm_pc_cfg& cfg, bool enlarged = false)
{
    pm::Settings s = pm::ForRoute(pc->s, RouteOf(cfg, enlarged), AnswersOf(cfg) | (enlarged ? pm::settings::kAnswer_enlarged : 0u));
    if (cfg.sr) s.target = TargetFor(cfg.out_width, cfg.out_height);
    else s.sharper = pm::kOff;
    s.autoCap = cfg.most;
    return s;
}

// a late film gave the anime upscaler up, by the preset's list walked down to that code
static bool AnimeGiven(const pm_pc* pc, int code) { return pm::step::GivenUp(pm::policy::OrderOf(pc->s.preset), code, pm::step::kAnimeStep); }
// another graph makes the pictures from here: so many of the first ones say nothing (a source picture's, times how late they come and three more)
constexpr int kGraceFrames = 3;
static void NewGraph(pm_pc* pc, bool first) { pc->plays.NewGraph(std::max(pm::step::LateFilm::kWarmUp, (pm::LateBy(pc->ps) + kGraceFrames) * std::max(1, pc->k)), first); }

static pm::Upscaler DefaultSr(const pm::Gpu& g)
{
    return g.has(pm::kCapRtxVsr) ? pm::Upscaler::Rtx : g.has(pm::kCapFsrSr) ? pm::Upscaler::Fsr : pm::Upscaler::Nis;
}

// Auto for this stream: the user's PushMPC settings, the measured content (content_class / content_cg), and what the
// route allows (the output size, real frames of the player's or of pushcore's, the caller's own switches). since: what happened since Auto last decided; it says whether the
// count may move (logic/auto/step/count.h). cfg.most, a late film's limit, takes it down; code: how far down the preset's list a late film is.
// lowerOnly (pm_pc_reopen_drawn): a first decision again, but frame generation never above the running multiplier (the
// caller's pictures are made for it): a higher one keeps the running frame generation side, a lower one is taken.
static void PlanOf(pm_pc* pc, const pm_pc_cfg& cfg, bool enlarged, const pm::step::Since& since, int code, pm::Choice& c, pm::PlanSettings& ps, bool lowerOnly)
{
    const bool open = since.Free();   // as a first decision: nothing that runs holds it
    CoreHost& host = CoreHost::Get();
    host.Costs(pc->token, pc->costs);
    const bool realOut = cfg.real_out != 0;
    const int waits = !realOut ? 0 : cfg.held_wait ? pm::kLateHeld : cfg.waits;   // what changes the real pictures needs a caller that takes them
    pm::Settings s = ViewOf(pc, cfg, enlarged);
    pm::Source src = pc->src;
    src.contentClass = std::clamp(cfg.content_class, 0, 4);
    src.contentCg = src.contentClass == pushmpc::content::kDrawn && cfg.content_cg != 0;
    src.contentConf = src.contentClass ? 1.0f : 0.0f;
    // deband, Neural Rendering: only where the real frames are pushcore's too (else generated frames alone would differ from the real ones)
    const bool nrLeftOut = !realOut && s.cleanUp != pm::kOff;
    if (nrLeftOut) s.cleanUp = pm::kOff;
    if (!realOut && !(pm::kRoutes[RouteOf(cfg, enlarged)].hostDraws & pm::settings::kStage_vision)) s.colourVision = 0;
    if (!realOut || cfg.deband == 0) s.deband = pm::kOff;
    else if (cfg.deband == 1) s.deband = 1;
    src.atOnce = waits < pm::kLateGrain;
    // P416 guard: a caller without pushcore's upscaler (sr 0) never takes the anime upscaler's frame generation step
    // (Prefer visuals can lower it for the anime upscaler, decide.h AnimeStepKept): Auto decides as on a GPU
    // without the anime upscaler, the whole plan (multiplier, method, quality) of that decision
    // P427: the same with sr 1 wherever the anime upscaler will not run (anime_model NONE, as Kodi opens; a core or GPU
    // without it): an anime-lowered step is never applied unless the anime upscaler really runs. Decided up front where the
    // inputs say so; and when Auto still picks it but it cannot run (no model), decided once more without it
    const bool animeCan = pc->g.has(pm::kCapAnimeSr);
    const bool animePinned = cfg.anime_model >= 0 && cfg.anime_model < pm::kAnimeSrModels && ((enlarged && pc->ask.Pinned()) || !AnimeGiven(pc, code));   // the output's model is the user's own word: a late film gives made pictures up, not that
    bool moved = !open && pc->asks && cfg.most != pc->cfg.most;
    pm::Running run;
    if (!open) run = pm::step::State{ true, pc->ps.fgBackend, pc->ps, false, false, 0, 0 }.running();
    run.ladderUpCap = code;
    pm::Gpu g = pc->g;
    if (enlarged) {   // the caller's own stages have no upscaler, and what stands in for the anime one is the output's scaler
        g.stages = StagesOf(cfg, true);
        if (!pc->ask.Wish().driver) g.available &= ~(1u << pm::kCapRtxVsr | 1u << pm::kCapIvsr);
    }
    if (!cfg.sr || !animeCan || !(animePinned || cfg.anime_model == PM_PC_ANIME_AUTO)) g.available &= ~(1u << pm::kCapAnimeSr);
    for (int pass = 0; pass < 2; ++pass) {
        const auto plan = [&](const pm::Settings& as, const pm::Running& r) { return pc->pace.Decide(src, [&](const pm::Source& x) { return pm::Decide(as, x, pc->real, pc->costs, g, r); }); };
        c = pm::step::PlanCount(since, pc->c, s, run, plan);
        moved |= pc->asks && pm::step::Moves(since, pc->c, c);
        if (!cfg.sr) break;
        const bool autoAnime = c.sr && c.srMethod == pm::Upscaler::Anime;
        if (s.sharper == pm::kOff) { c.sr = false; break; }   // the user's word wins, at the open too; switched off in the film: the hand-out resizes
        // the output size is fixed for the stream: pushcore's upscaler always runs (Auto would only leave it out to make
        // room for frame generation, and the player shows this size anyway)
        if (!c.sr) { c.sr = true; c.srLevel = std::max(1, c.srLevel); }
        if (animePinned && animeCan && !autoAnime)   // it runs whatever the plan took: what it costs belongs to the plan, or a late film would not know what it gains without it
            c.predictedMs += pm::AnimeSrCostMs(cfg.anime_model, src.w, src.h, cfg.out_width, cfg.out_height, pc->costs.card, pc->costs.animeSrLearned[cfg.anime_model]);
        if (animePinned && animeCan) { c.srMethod = pm::Upscaler::Anime; c.animeModel = cfg.anime_model; }
        else if (cfg.anime_model != PM_PC_ANIME_AUTO && c.srMethod == pm::Upscaler::Anime) c.animeModel = -1;
        if (c.srMethod == pm::Upscaler::Anime && c.animeModel < 0) c.srMethod = DefaultSr(pc->g);
        if (autoAnime && c.srMethod != pm::Upscaler::Anime && g.has(pm::kCapAnimeSr)) { g.available &= ~(1u << pm::kCapAnimeSr); continue; }
        break;
    }
    if (nrLeftOut) c.cleanNote = L"off, this player's output keeps its own real pictures here";
    ps = ToCore(s, c, pc->disp, pc->w, pc->h, pc->src.hdr, pc->src.hdr || AnswersOf(cfg), RouteOf(cfg, enlarged), pc->light, AskedOf(cfg, enlarged));
    if (!s.enable) {   // switched off while the film plays: nothing is added. HDR10 made from SDR goes on, the player was told of it
        s.smoother = s.sharper = s.cleanUp = s.deband = pm::kOff; s.grainRemoval = pm::kOff; s.colourVision = 0; s.enable = pc->outHdr && !pc->src.hdr;
        c = pm::Decide(s, src, pc->real, pc->costs, pc->g);
        ps = ToCore(s, c, pc->disp, pc->w, pc->h, pc->src.hdr, pc->src.hdr || AnswersOf(cfg), RouteOf(cfg), pc->light, AskedOf(cfg));
        return;
    }
    if (PushCoreStats st; ps.plan) pm::LivePlanOf(ps, c, host.Stats(st) ? int(st.liveMultiplierMax) : 0);   // the graph that runs cannot change its count live: one fixed count, the plan's
    if (open && !lowerOnly && pc->testOpenMaxK >= 1 && ps.multiplier > uint32_t(pc->testOpenMaxK)) ps.multiplier = uint32_t(pc->testOpenMaxK), ps.plan = 0, pm::ChoiceMultOf(c, ps.multiplier, 0);
    if (!open || lowerOnly) {
        const pm::PlanSettings& o = pc->ps;
        if (!lowerOnly && ps.sr && ps.srMethod == o.srMethod) ps.srQuality = o.srQuality;
        // a plan that could not keep the count (no way makes it any more), or a setting of the user's for a caller that cannot take another one: the
        // caller's pictures are made for it, so it runs on as it is. A caller whose late film moves its limit takes another count (pm_pc_cfg.most): a
        // lower one never with a higher quality of the same method, so the time it frees stays free (as step/keeps.h does it for MPC)
        const bool noCheaper = ps.fgBackend == o.fgBackend && !pm::step::FgQualityLower(c.fgMethod, pm::CoreFgQuality(c.fgMethod, o), c.fgQuality);
        const bool stays = lowerOnly ? pm::PlanMult(ps.multiplier, ps.plan) > pm::PlanMult(o.multiplier, o.plan) : !moved && (ps.multiplier != o.multiplier || ps.plan != o.plan);
        if (stays) ps.multiplier = o.multiplier, ps.plan = o.plan, pm::ChoiceMultOf(c, o.multiplier, o.plan);   // the next plan starts from the count that runs
        if (stays || (moved && cfg.most && ps.multiplier > 1 && noCheaper)) {
            ps.fgBackend = o.fgBackend; ps.vfgQuality = o.vfgQuality; ps.fgTier = o.fgTier;
            ps.fgLite = o.fgLite; ps.cutGuard = o.cutGuard; ps.subtitleHold = o.subtitleHold; ps.hudLock = o.hudLock;
        }
    }
    // held-frame re-timing once more at the multiplier that stays, and grain removal (pm::HeldFill, the one rule): for a caller that takes a pair's frames
    // so late; the re-timing from Animation where the caller leaves it to Auto, or its fixed count
    pm::HeldFill(ps, s, c, cfg.held_frames == PM_PC_AUTO ? waits : std::min(waits, pm::kLateHeld - 1), std::max(cfg.held_frames, 0));
}

static pm::Extent EnlargedTo(const pm_pc* pc) { return pm::Enlarged({ pc->w, pc->h }, pm::TargetExtent(TargetFor(pc->ask.Wish().width, pc->ask.Wish().height), 0)); }   // the core's own box for that size
static bool ClassDue(const pm_pc* pc) { return pc->ask.ClassDue(pm::MonoS(), pm::step::kParams.animeModelGapS); }
// the player's output draws enlarged pictures (pm_enlarged.h), this caller takes every picture of the core's, and there is room for them: the configuration Auto plans the upscaler under
static bool Wishes(const pm_pc* pc, const pm_pc_cfg& cfg, pm_pc_cfg& with)
{
    const pm_enlarged_wish& w = pc->ask.Wish();
    if (!pc->zc || cfg.sr || !pc->ask.Wanted() || !cfg.real_out || (!cfg.held_wait && cfg.waits < pm::kLateGrain)) return false;
    if (!pc->Enlarges(pc->ps) && !pmpc::EnlargedStore::Fits(RoomOf(pc), { EnlargedTo(pc).w, EnlargedTo(pc).h, pc->outBits }, pmpc::EnlargedStore::kUsual)) return false;
    with = cfg;
    with.sr = 1; with.out_width = w.width; with.out_height = w.height; with.real_out = 1; with.anime_model = w.model >= 0 ? w.model : PM_PC_ANIME_AUTO;
    if (w.model >= 0 || ClassDue(pc)) return true;
    const bool drawn = pushmpc::content::PolicyFor(cfg.content_class, cfg.content_cg != 0).animeUpscaler, runs = pc->Enlarges(pc->ps);   // too early for the class to switch again
    if (runs && !drawn) with.anime_model = int(pc->ps.animeSrModel);
    return runs || !drawn;
}
// Auto for this stream. With an output that draws enlarged pictures the plan has the upscaler in it, where Auto takes the anime one; any other is the output's own work, and the
// plan the one without
static void Build(pm_pc* pc, const pm_pc_cfg& cfg, const pm::step::Since& since, int code, pm::Choice& c, pm::PlanSettings& ps, bool lowerOnly = false)
{
    if (pm_pc_cfg with; Wishes(pc, cfg, with)) {
        PlanOf(pc, with, true, since, code, c, ps, lowerOnly);
        if (ps.sr && ps.srMethod == PUSHCORE_SR_METHOD_PMML) return;
    }
    PlanOf(pc, cfg, false, since, code, c, ps, lowerOnly);
}

// the upscaler that runs (PushCoreStats.srMethod / animeSrModel, as the filter's status line reads it): none until the core reports one
struct RunningSr { uint32_t method = PUSHCORE_SR_METHOD_NONE; int anime = -1; };
static RunningSr SrRunning(const pm_pc* pc)
{
    if (!CoreHost::Get().Answers()) return {};
    const bool queued = pc->later && !pc->atSeek;
    if (queued || pc->pending) {   // what was asked for last
        const pm::PlanSettings& p = queued ? pc->laterPs : pc->ps;
        if (!p.sr) return {};
        return { p.srMethod, p.srMethod == PUSHCORE_SR_METHOD_PMML ? int(p.animeSrModel) : -1 };
    }
    PushCoreStats st;
    if (!CoreHost::Get().Stats(st)) return {};
    return { st.srMethod, st.srMethod == PUSHCORE_SR_METHOD_PMML && st.animeSrModel != ~0u ? int(st.animeSrModel) : -1 };
}

// the core's pictures leave with Colour vision assist (under the host's lock): its own word. An instance that lost the core to another keeps what was true of its last pictures
static bool Recoloured(pm_pc* pc)
{
    const CoreHost& host = CoreHost::Get();
    if (host.Owns(pc->token)) pc->recoloured = host.OutInfo().recoloured != 0;
    return pc->recoloured;
}

// the plan's frame generation in the log: multiplier, method, and why it is no higher
static std::string FgWords(uint32_t k, const pm_pc& pc) { const pm::Choice& c = pc.c; return std::format("x{} {} [stopped at: {}]", k, Narrow(pm::FgMethodLabel(c.fgMethod, pc.g)), Narrow(c.stoppedAt)); }

static void Describe(pm_pc* pc, const char* how, double ms, bool device)
{
    CoreHost& host = CoreHost::Get();
    const PushCoreOutputInfo& oi = host.OutInfo();
    const pm::Choice& c = pc->c;
    const PushCoreSettings& ps = pc->ps;
    const RunningSr run = SrRunning(pc);
    const std::string un = Narrow(pm::UpscalerName(pm::UpscalerOfCore(run.method), int(ps.srQuality), run.anime));
    const std::string sr = un.empty() ? std::string(ps.sr ? "no upscaler runs" : "source size") : std::format("upscaler to {}x{}: {}", oi.width, oi.height, un);
    pc->describe = std::format("{} ({} in {:.0f} ms on {}; Auto: {}; {}; held frames {}{}{}; deband {}; content {}{}{}{}){}", oi.description, how, ms,
                               host.DeviceName(), FgWords(uint32_t(c.multiplier), *pc), sr, ps.heldFrames,
                               ps.holdFlags ? std::format(", holds 0x{:X}", ps.holdFlags) : std::string(),
                               ps.heldFrames ? std::format(", animation mode {}", ps.animationMode) : std::string(),
                               ps.deband ? std::format("on ({})", ps.debandStrength) : std::string("off"), pc->cfg.content_class,
                               pc->cfg.content_cg ? " (CG)" : "", ps.grainRemoval ? "; grain removal on" : "", c.cleanNote.empty() || c.cleanNote == L"off" ? std::string() : "; Neural Rendering " + Narrow(c.cleanNote), device ? "; zero copy on the player's D3D11 device" : "");
}

// the host's callbacks for this owner (set again after every acquire: CoreHost::Release clears them)
static void Hook(pm_pc* pc)
{
    CoreHost& host = CoreHost::Get();
    host.handW = pc->ow; host.handH = pc->oh;   // the player's size for the stream, whatever the running graph makes
    if (pc->zc) {
        host.sourceTex = [pc](int64_t, ID3D11Texture2D*& tex, uint32_t& slice) { tex = pc->zc->curTex; slice = pc->zc->curSlice; return tex != nullptr; };
        host.rawOut = [pc](const PushCoreFrame& fr, std::string& err) { return ZcOut(pc, fr, err); };
        host.source = nullptr; host.alloc = nullptr; host.release = nullptr; host.tag = nullptr;
        return;
    }
    host.sourceTex = nullptr; host.rawOut = nullptr;
    host.source = [pc](int64_t, PlaneView& v) { v = pc->cur; return v.data[0] != nullptr; };
    host.alloc = [pc](uint32_t w, uint32_t h, OutImage& img) -> bool {
        const size_t bps = pc->outBits > 8 ? 2 : 1, ysz = size_t(w) * h * bps, csz = size_t(w / 2) * (h / 2) * bps;
        auto& b = pc->buf[pc->bufNext]; pc->bufNext = (pc->bufNext + 1) % 4;
        b.resize(ysz + 2 * csz);
        img.data[0] = b.data(); img.data[1] = b.data() + ysz; img.data[2] = b.data() + ysz + csz;
        img.stride[0] = ptrdiff_t(w * bps); img.stride[1] = img.stride[2] = ptrdiff_t((w / 2) * bps);
        img.handle = &b;
        return true;
    };
    host.release = [](void*) {};
    host.tag = [pc](int64_t pts, bool generated, void* handle) {
        if ((!generated && !pc->realOut()) || !pc->dest) return;
        const pm_pc_out* d = pc->dest(pc->user, pts);
        if (!d) return;
        auto* b = static_cast<std::vector<uint8_t>*>(handle);
        const uint32_t w = pc->ow, h = pc->oh;
        const size_t bps = pc->outBits > 8 ? 2 : 1, ysz = size_t(w) * h * bps, csz = size_t(w / 2) * (h / 2) * bps;
        if (b->size() < ysz + 2 * csz) return;
        const uint8_t* srcp[3] = { b->data(), b->data() + ysz, b->data() + ysz + csz };
        for (int i = 0; i < 3; ++i) {
            const uint32_t pw = (i ? w / 2 : w), ph = (i ? h / 2 : h);
            for (uint32_t r = 0; r < ph; ++r) memcpy(d->data[i] + ptrdiff_t(r) * d->stride[i], srcp[i] + size_t(r) * pw * bps, pw * bps);
        }
        pc->handed++;
        if (pc->done) pc->done(pc->user, pts);
    };
}

// the pictures handed out, from what the core opened with: HDR10 is 10 bit whatever the source; planes: the host converts them (its format is per stream, set
// again after every acquire, the core may have been opened again)
static bool OutAs(pm_pc* pc, bool planes, std::string& e)
{
    CoreHost& host = CoreHost::Get();
    pc->outHdr = host.OutInfo().hdrOutput != 0;
    pc->outBits = pc->bits > 8 || pc->outHdr ? 10 : 8;
    pc->outAs = pm::HandedOut(pc->cfg.matrix, pc->cfg.range, pc->outHdr && !pc->src.hdr);
    return !planes || host.ConfigureEgress(pc->outBits > 8 ? OutFmt::Yuv420P10 : OutFmt::Yuv420P8, pc->outAs, e);
}

// the film among this player's, by the caller's number or by the open's
static std::string FilmOf(const pm_pc* pc) { return pc->cfg.film ? "caller's " + std::to_string(pc->cfg.film) : std::to_string(pc->film); }
// pushcore for the current pc->ps (open, or setSettings + reload when only the settings differ)
static bool AcquireFor(pm_pc* pc, Reuse& how, double& ms, std::string& e)
{
    CoreHost& host = CoreHost::Get();
    pc->key.settings.assign(reinterpret_cast<const uint8_t*>(&pc->ps), reinterpret_cast<const uint8_t*>(&pc->ps) + sizeof(PushCoreSettings));
    how = Reuse::Open; ms = 0;
    pc->token = host.Acquire(pc->key, pc->si, pc->ps, how, ms, e);
    if (!pc->token) { e = "pushcore_open: " + e; return false; }
    host.Film(pc->costs, pc->g, FilmOf(pc));
    Hook(pc);
    host.Live().box.Look(pc->watch.Last());
    host.Live().box.Cost([notes = host.Notes()](double paint) { notes->Work(pm::measure::element::StatusText, paint); });
    return true;
}
// the most pictures per source picture: the graph's own count, whatever the last pair ran at (1: no frame generation runs)
static int GraphK(const pm_pc* pc)
{
    const uint32_t k = CoreHost::Get().OutInfo().multiplier;
    return int(std::clamp<uint32_t>(!k || (k > 1 && pc->ps.plan) ? pc->ps.multiplier : k, 1, PUSHCORE_MAX_MULTIPLIER));
}
static void Queue(pm_pc* pc, const pm_pc_cfg& next, const pm::PlanSettings& ps, bool lower) { pc->later = next; pc->laterPs = ps; pc->lower = lower; pc->atSeek = false; }
// other settings while pictures play: nothing is dropped, the running graph plays on until the new one takes over at a push (CoreHost::ChangeTo). The
// answers tell of what was asked for at once, the count per pair of what runs. 0 under way (or it runs already), -1 not applied
static int Beside(pm_pc* pc, const pm_pc_cfg& next, const pm::Choice& c, const pm::PlanSettings& ps, const pm::Settings& s, bool user, std::string& e)
{
    CoreHost& host = CoreHost::Get();
    const auto ended = [pc, oldS = pc->s, oldPs = pc->ps, oldC = pc->c, oldCfg = pc->cfg, t0 = GetTickCount64()](const std::string& why, bool) {
        pc->pending = false; pc->news |= CoreHost::Get().Answers();   // out for this film: nothing runs from here
        NewGraph(pc, true);
        if (why.empty()) {
            pc->runs = pc->ps; pc->k = GraphK(pc); pc->updates++; pc->stale = true;
            std::string e2;
            if (!OutAs(pc, !pc->zc, e2)) Say(pc->cfg, "the pictures' conversion: " + e2);
            Describe(pc, "while the film plays", double(GetTickCount64() - t0), pc->zc != nullptr);
            return Say(pc->cfg, "update: " + pc->describe);
        }
        if (!pc->later) { Queue(pc, pc->cfg, pc->ps, pc->lower); pc->atSeek = CoreHost::Get().Answers(); }   // refused by a core that is out of reach: it runs once that is back
        pc->s = oldS; pc->ps = oldPs; pc->c = oldC; pc->cfg = oldCfg;
        pc->refused = "update not applied: " + why;
        Say(pc->cfg, pc->refused + (CoreHost::Get().Answers() ? "; what ran plays on" : ""));
    };
    if (next.content_class != pc->cfg.content_class || next.content_cg != pc->cfg.content_cg) host.why = pm::OsdWhy::Content;
    const bool was = pc->ps.sr != 0;   // without the upscaler the graph makes the film's own size, the hand-out keeps the player's
    pc->s = s; pc->ps = ps; pc->c = c; pc->cfg = next; pc->pending = true; pc->refused.clear();
    const pm::Extent to = pc->Enlarges(ps) ? EnlargedTo(pc) : pm::Extent{ pc->ow, pc->oh };
    host.ChangeTo(ps, { .size = (ps.sr != 0) == was, .count = user && !pc->asks }, user, ended, to);
    e = pc->refused;
    return e.empty() ? 0 : -1;
}
static bool SameCore(const PushCoreSettings& a, const PushCoreSettings& b) { return memcmp(&a, &b, sizeof(a)) == 0; }
// nothing plays and the core is in reach: a change is made in the running graph's place, on the caller's own thread. Else beside it, or not at all (CoreHost::ChangeTo)
static bool InPlace(const pm_pc* pc) { return !pc->pushed && CoreHost::Get().Answers(); }
// other settings for the running stream, or back to what ran: 0 applied or under way, 1 nothing for pushcore to do, -1 not applied, -2 nothing runs any more
static int Apply(pm_pc* pc, const pm_pc_cfg& next, const pm::Choice& c, const pm::PlanSettings& ps, const pm::Settings& s, std::string& e)
{
    CoreHost& host = CoreHost::Get();
    if (SameCore(ps, pc->ps)) { pc->s = s; pc->ps = pc->runs = ps; pc->c = c; pc->cfg = next; return 1; }
    if (!InPlace(pc)) return Beside(pc, next, c, ps, s, !(s == pc->s), e);
    const pm::PlanSettings oldPs = pc->ps; const pm::Choice oldC = pc->c; const pm_pc_cfg oldCfg = pc->cfg;
    const uint32_t ow = pc->ow, oh = pc->oh;
    const bool allWas = pc->realOut();
    host.Release(pc->token);
    if (next.content_class != oldCfg.content_class || next.content_cg != oldCfg.content_cg) host.why = pm::OsdWhy::Content;
    pc->ps = ps; pc->c = c; pc->cfg = next;
    Reuse how = Reuse::Open; double ms = 0;
    bool ok = AcquireFor(pc, how, ms, e);
    if (ok && s.enable && !pc->Enlarges(ps) && (host.OutInfo().width != ow || host.OutInfo().height != oh)) { ok = false; e = std::format("the output became {}x{}", host.OutInfo().width, host.OutInfo().height); host.Release(pc->token); }
    if (ok && (host.OutInfo().hdrOutput != 0) != pc->outHdr) { ok = false; e = "the pictures would change between SDR and HDR"; host.Release(pc->token); }
    if (!ok) {
        // back to what ran (the core reloads with it); the caller keeps playing
        pc->ps = oldPs; pc->c = oldC; pc->cfg = oldCfg;
        std::string e2;
        if (!AcquireFor(pc, how, ms, e2)) { e = "update failed (" + e + ") and the open settings did not come back: " + e2; return -2; }
        e = "update not applied: " + e;
        return -1;
    }
    (void)OutAs(pc, !pc->zc, e);
    pc->s = s; pc->runs = ps; pc->news |= pc->k != GraphK(pc) || pc->realOut() != allWas; pc->k = GraphK(pc);   // told to the caller: another count, or the real pictures are the core's from here
    pc->updates++;
    Describe(pc, ReuseName(how), ms, pc->zc != nullptr);
    Say(pc->cfg, "update: " + pc->describe);
    return 0;
}

// Auto for this stream, up to the settings pushcore would get (the host loaded; no device, no core taken)
// test hook (WARP only): the window's screen from PUSHMPC_TEST_PC_SCREEN (SDR or HDR) in place of the user's
static bool TestScreen(const pm_pc_cfg& cfg, pm::Display& d, pm::display::OutputLuminance& light)
{
    constexpr float kPeak = 1000, kFullFrame = 400;   // cd/m2: a bright HDR monitor
    const std::wstring screen = pm_env_wstr(L"PUSHMPC_TEST_PC_SCREEN");
    if (cfg.warp != 1 || screen.empty()) return false;
    d.hdr = screen == L"HDR"; d.hdrRead = true; light.peakNits = kPeak; light.fullFrameNits = kFullFrame;
    return true;
}
// the user's stored settings under what the caller sets itself; read at the open and again while the file plays
static pm::Settings UserSettings(const pm_pc_cfg& cfg, bool tell = false)
{
    pm::Settings s = pm::LoadSettings();
    // P416 test hook (tests only: honoured on WARP, cfg.warp 1, which no player sets outside its tests): the Auto preset
    // from PUSHMPC_TEST_PC_PRESET (Visuals / Smoothness) in place of the registry's, so the stub-core tests run both
    // presets without writing the user's settings. Read on every open (GetEnvironmentVariableW: the test sets it at run time)
    if (cfg.warp == 1) {
        const std::wstring p = pm_env_wstr(L"PUSHMPC_TEST_PC_PRESET");
        if (!p.empty()) { pm::stored::ReadValue(pm::settings::kTable[pm::settings::kRow_preset], pm::stored::Value{ p }, s.preset, pm::stored::kIni); if (tell) Say(cfg, "test hook: Auto preset " + s.preset); }
    }
    // the caller's Smoother and Steady logos (their interface integers, kAbi_*): Auto keeps the PushMPC setting; a multiplier
    // above the core's own ceiling is that ceiling; an integer neither row names is logged once
    const bool legal = pm::wire::Over(pm::settings::kAbi_smoother, std::min(cfg.smoother, pm::Caps{}.vfg), s.smoother);
    pm::wire::TellOnce(pm::wire::Over(pm::settings::kAbi_hudLock, cfg.hud_lock, s.hudLock) && legal, [&] { if (tell) Say(cfg, "Frame generation " + std::to_string(cfg.smoother) + " / Steady logos " + std::to_string(cfg.hud_lock) + ": not legal, the PushMPC settings run"); });
    return s;
}
static void Prepare(pm_pc* pc, const pm_pc_cfg* cfg, bool callerDraws = false)   // callerDraws: pm_pc_hdr, the player makes the HDR picture itself
{
    CoreHost& host = CoreHost::Get();
    pc->cfg = *cfg;
    pc->cfg.core_dir = nullptr;   // the caller's string is not kept
    pc->w = cfg->width; pc->h = cfg->height; pc->bits = cfg->bits;
    // Auto with the user's PushMPC settings; the route's limits are applied in Build
    pm::Settings& s = pc->s;
    s = UserSettings(*cfg, true);
    pc->watch.Start(s);
    // P427 test hook (WARP only, read at the open alone): the open's frame generation multiplier capped, so a reopen row
    // can see the lower-only rule keep the open's step when the new decision asks for more
    pc->testOpenMaxK = cfg->warp == 1 ? _wtoi(pm_env_wstr(L"PUSHMPC_TEST_PC_OPEN_MAX_K").c_str()) : 0;
    const bool testNoAnime = cfg->warp == 1 && pm_env_wstr(L"PUSHMPC_TEST_PC_NO_ANIME_SR") == L"1";   // the same, for the guard's row: a GPU without the anime upscaler
    pm::Gpu& g = pc->g;
    PushCoreCaps caps;
    g = pm::GpuOf(host.Caps(caps) ? &caps : nullptr, StagesOf(*cfg), [](const char* t) { return Widen(t); });
    if (testNoAnime) g.available &= ~(1u << pm::kCapAnimeSr);
    if (!cfg->rtx_hdr && (callerDraws || !cfg->shows_hdr10) && g.has(pm::kCapRtxHdr)) { g.available &= ~(1u << pm::kCapRtxHdr); g.reason[pm::kCapRtxHdr] = L"this player cannot run it for these pictures"; }
    (void)host.LostFor(-1);   // another stream
    pc->costs = host.CostsOf(g);
    pm::Source& src = pc->src;
    src.w = cfg->width; src.h = cfg->height;
    src.fps = cfg->fps_num > 0 && cfg->fps_den > 0 ? double(cfg->fps_num) / cfg->fps_den : pm::kFilmFps;
    src.hdr = IsHdrTransfer(cfg->transfer); src.tenBit = cfg->bits > 8;
    src.bppEq = pm::BitsPerPixel(cfg->h264_bits, src.w, src.h, src.fps, 0);
    // the display: the caller's window, where it is not known the primary monitor (VRR as for a windowed player); full screen
    // from the player's own option (cfg->fullscreen), which also lets G-SYNC fullscreen-only count (ResolveDisplay)
    const bool hdr10 = !src.hdr && AnswersOf(*cfg);
    const HWND window = cfg->window ? static_cast<HWND>(cfg->window) : hdr10 ? pmvs::ProcessPlayerWindow() : nullptr;   // HDR is a matter of the one screen the player is on
    pc->real = ResolveDisplay(pm::QueryDisplay(window, s.vrr, g.nvidia()), true, s.vrr, cfg->display_hz, -1, cfg->fullscreen ? 1 : 0);
    if (TestScreen(*cfg, pc->real, pc->light)) Say(*cfg, "test hook: the screen");
    else if (callerDraws || hdr10) pm::hdr::ScreenLight(window, pm::hdr::ScreenHost::Open(Log, true).get(), pc->light);
    pc->disp = pc->real;
    pm::TellRoute(s, RouteOf(*cfg), Log, AnswersOf(*cfg), host.Number());
    pc->plays.Told([pc](const std::string& line) { Say(pc->cfg, line); });
    pc->plays.Open("", s.preset, pm::MonoS()); pc->plays.Rate(src.fps); pc->plays.Screen(pc->real.refreshHz, pc->real.vrr);
    Build(pc, *cfg, pc->plays.Happened(), 0, pc->c, pc->ps);
    pc->plays.Decided();
    pc->disp.hdr = src.hdr || (hdr10 && pc->c.hdr);   // what the core's pictures are for: HDR sources stay HDR10 (the player presents them), SDR stays SDR unless SDR to HDR runs
}


// the one Enable gate of every caller (VLC's filter and its Direct3D 11 output), then the configuration: off, nothing is checked, loaded or opened
static bool Allowed(const pm_pc_cfg* cfgIn, pm_pc_cfg& cfgv, std::string& e)
{
    if (!pm::store::Enabled(pm::kRouteCount)) { e = "PushMPC is off (Enable = 0)"; return false; }   // route-less: cfgIn is unchecked here
    return ReadCfg(cfgIn, cfgv, e);
}
// the configuration's checks and the host's load (the open's first steps; pm_pc_decide stops after them)
static bool LoadFor(const pm_pc_cfg* cfgIn, pm_pc_cfg& cfgv, std::string& e)
{
    if (!Allowed(cfgIn, cfgv, e)) return false;
    // BT.709, BT.2020 and BT.601 (5 / 6: pushcore decodes it, PushCoreGpu.cpp's matrix switch; the YUV handed back is
    // made with the source's own coefficients, pm::HandedOut, so the player's reading of it stays right)
    if (!(cfgv.matrix == 1 || cfgv.matrix == 9 || cfgv.matrix == 10 || cfgv.matrix == 5 || cfgv.matrix == 6)) {
        e = std::format("pm_pushcore: matrix {} (not BT.709, BT.2020 or BT.601: the portable engine)", cfgv.matrix);
        return false;
    }
    CoreHost& host = CoreHost::Get();
    HostPaths paths;
    paths.coreDir = cfgv.core_dir && *cfgv.core_dir ? cfgv.core_dir : pm::InstalledPart(L"core", L"CoreFolder");
    const std::wstring rt = pm::InstalledPart(L"runtime", L"RuntimeRoot");
    paths.runtimeDir = GetFileAttributesW(rt.c_str()) != INVALID_FILE_ATTRIBUTES ? rt : paths.coreDir;
    const std::wstring sh = paths.coreDir + L"\\shaders";
    if (GetFileAttributesW(sh.c_str()) != INVALID_FILE_ATTRIBUTES) paths.shaderDir = sh;
    paths.film = true;
    if (!host.Load(paths, e)) return false;
    return true;
}

static pm_pc* OpenImpl(const pm_pc_cfg* cfgIn, ID3D11Device* device, HANDLE mutex, int* kOut, char* err, size_t errsize)
{
    if (kOut) *kOut = 1;
    pm_pc_cfg cfgv;
    std::string e;
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    if (!LoadFor(cfgIn, cfgv, e)) { SetErr(err, errsize, e); return nullptr; }
    const pm_pc_cfg* cfg = &cfgv;
    if (device ? !host.AdoptDevice(device, mutex, e) : !host.EnsureDevice(0, cfg->warp ? AdapterPick::Warp : AdapterPick::Auto, e)) {
        SetErr(err, errsize, e); return nullptr;
    }

    auto* pc = new pm_pc();
    Prepare(pc, cfg);

    PushCoreStreamInfo& si = pc->si;
    si.structSize = sizeof(si);
    si.width = cfg->width; si.height = cfg->height;
    si.format = cfg->bits > 8 ? PUSHCORE_INPUT_P010 : PUSHCORE_INPUT_NV12;
    si.fpsNum = cfg->fps_num; si.fpsDen = cfg->fps_den;
    si.range = cfg->range; si.matrix = cfg->matrix; si.primaries = cfg->primaries; si.transfer = cfg->transfer;
    si.masteringPeakNits = cfg->mastering_peak_nits; si.maxCllNits = cfg->max_cll_nits; si.maxFallNits = cfg->max_fall_nits;
    si.displayHdr = pc->disp.hdr ? 1u : 0u;
    CoreKey& key = pc->key;
    key.width = si.width; key.height = si.height; key.format = si.format; key.fpsNum = si.fpsNum; key.fpsDen = si.fpsDen;
    key.range = si.range; key.matrix = si.matrix; key.primaries = si.primaries; key.transfer = si.transfer; key.displayHdr = si.displayHdr;
    key.meta = { si.masteringPeakNits, si.maxCllNits, si.maxFallNits };
    key.adapterLuid = host.DeviceLuid();
    Reuse how = Reuse::Open; double ms = 0;
    if (!AcquireFor(pc, how, ms, e)) { SetErr(err, errsize, e); delete pc; return nullptr; }
    const PushCoreOutputInfo& oi = host.OutInfo();
    if (!cfg->sr && (oi.width != cfg->width || oi.height != cfg->height)) {
        host.Release(pc->token);
        SetErr(err, errsize, std::format("pushcore output {}x{} differs from the source {}x{}", oi.width, oi.height, cfg->width, cfg->height));
        delete pc; return nullptr;
    }
    if (cfg->sr && ((oi.width & 1) || (oi.height & 1) || oi.width < 16 || oi.height < 16)) {
        host.Release(pc->token);
        SetErr(err, errsize, std::format("pushcore output {}x{} cannot be handed out as 4:2:0", oi.width, oi.height));
        delete pc; return nullptr;
    }
    pc->ow = oi.width; pc->oh = oi.height;
    if (!OutAs(pc, !device, e)) { host.Release(pc->token); SetErr(err, errsize, "egress: " + e); delete pc; return nullptr; }
    if (device) {
        pc->zc = new Zc();
        if (!ZcSetup(*pc->zc, *pc, device, pc->ow, pc->oh, e)) {
            host.Release(pc->token); SetErr(err, errsize, "zero copy: " + e); delete pc->zc; delete pc; return nullptr;
        }
    }
    pc->runs = pc->ps;
    pc->k = GraphK(pc);
    Describe(pc, ReuseName(how), ms, device != nullptr);
    Say(pc->cfg, pc->describe);
    Hook(pc);   // the zero-copy objects exist now
    if (kOut) *kOut = pc->k;
    return pc;
}

extern "C" pm_pc* pm_pc_open(const pm_pc_cfg* cfg, int* kOut, char* err, size_t errsize)
{
    return OpenImpl(cfg, nullptr, nullptr, kOut, err, errsize);
}

extern "C" pm_pc* pm_pc_open_d3d11(const pm_pc_cfg* cfg, void* device, void* mutex, int* kOut, char* err, size_t errsize)
{
    if (!device) { SetErr(err, errsize, "no D3D11 device"); if (kOut) *kOut = 1; return nullptr; }
    return OpenImpl(cfg, static_cast<ID3D11Device*>(device), static_cast<HANDLE>(mutex), kOut, err, errsize);
}

extern "C" uint32_t pm_pc_abi(void) { return PM_PC_ABI; }

// the most pictures a late film still takes: this bridge's own word where the caller tells which pictures came, else the caller's limit
static int MostOf(const pm_pc* pc, int callers) { return pc->told ? pc->plays.Cap() : callers; }
// Auto again for `next` (and other settings of the user's): Apply's answers; while another change is under way this one follows it
static int Replan(pm_pc* pc, const pm_pc_cfg& next, char* err, size_t errsize, const pm::Settings* user = nullptr)
{
    CoreHost& host = CoreHost::Get();
    const bool lower = pc->later && pc->lower;
    std::string e;
    pm::Choice c;
    pm::PlanSettings ps;
    const pm::Settings was = pc->s, now = user ? *user : was;
    const bool lifted = !pc->told && pc->cfg.most && (!next.most || next.most > pc->cfg.most);   // a caller with a rule of its own lifts its limit where the film breaks; this bridge's own says why itself (Happened)
    pc->s = now;
    pm::step::Since since; since.open = lower;
    if (pc->asks) { since = pc->plays.Happened(); since.open = lower; since.broke |= lifted; since.user |= !(now == was); }   // another count only for a caller that takes one
    Build(pc, next, since, pc->plays.Code(), c, ps, lower);
    pc->s = was;
    if (!host.Changing()) pc->plays.Decided();
    if (host.Changing()) {   // it follows that one, or is that one
        const bool coming = SameCore(ps, pc->ps), same = pc->later && !pc->atSeek ? SameCore(ps, pc->laterPs) : coming;
        if (coming) pc->later.reset(), pc->s = now, pc->cfg = next; else Queue(pc, next, ps, lower);
        return same ? 1 : 0;
    }
    pc->later.reset();
    const int r = Apply(pc, next, c, ps, now, e);
    if (r < 0) SetErr(err, errsize, e);
    return r;
}

extern "C" int pm_pc_plan(pm_pc* pc, int most, double* load)
{
    if (!pc || pc->measureOnly || most < 1 || !load) return 0;
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    pm_pc_cfg next = pc->later.value_or(pc->cfg);
    if (!host.Owns(pc->token) || ViewOf(pc, next).smoother != pm::kAuto) return 0;
    next.most = most;
    host.CatchUp(pc->token);
    pm::Choice c; pm::PlanSettings ps;
    Build(pc, next, { .open = true }, 0, c, ps);
    *load = c.budgetMs > 0 ? c.predictedMs / c.budgetMs : 0;
    return std::max(1, c.multiplier);
}

extern "C" int pm_pc_pair(pm_pc* pc, int64_t pts100ns, int discontinuity, double speed, int* k, int* most, char* err, size_t errsize)
{
    if (!pc || pc->measureOnly || !k || !most) { SetErr(err, errsize, "no instance"); return -1; }
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    pc->asks = true;
    *k = *most = pc->k;
    if (!host.Owns(pc->token)) { SetErr(err, errsize, "pushcore was taken over by another instance"); return -1; }
    {
        std::string e;
        if (!host.Settle(e)) { SetErr(err, errsize, e); return -1; }   // before the count: it is the new graph's
        *k = *most = pc->k;
    }
    speed = speed > 0 ? speed : 1.0;
    pc->plays.Speed(speed, pm::MonoS());
    pc->pace.Feed(pts100ns, discontinuity != 0, pc->src.fps, speed);
    int r = 1;
    if (pc->pace.Moved() && host.Takes()) {
        pm::Choice c;
        pm::PlanSettings ps;
        std::string e;
        Build(pc, pc->cfg, { .cadence = true }, pc->plays.Code(), c, ps);
        pc->pace.Take();
        if (ps.plan || pc->ps.plan) r = Apply(pc, pm_pc_cfg(pc->cfg), c, ps, pc->s, e);   // no one rate for them: what runs stays
        if (r < 0) SetErr(err, errsize, e);
    }
    pc->pairK = uint32_t(pc->pace.Next(pc->runs.plan, pc->runs.multiplier));
    *k = pc->pairK ? int(pc->pairK) : pc->k; *most = pc->k;
    return r < 0 ? r : std::exchange(pc->news, false) ? 1 : 0;
}

// the next film in what runs: what the last one was refused, and when its picture was measured another, says nothing of this one
static void NextFilm(pm_pc* pc) { pc->ask.NextFilm(); if (pc->zc) pc->zc->enlarged.Seen(); }
// the output's wish as it is now. Auto is asked only where the answer turns on it: a film that is not enlarged keeps the graph it has
static void WishLook(pm_pc* pc)
{
    if (!pc->zc || pc->cfg.sr) return;
    CoreHost& host = CoreHost::Get();
    const pm_enlarged_wish w = pmpc::WishOf(host.Device());
    if (!w.width) pc->zc->enlarged.Seen();   // nobody is to look at them now
    if (pc->ask.Gone(w, pm::MonoS())) return;
    if (pc->ask.Another(w)) NextFilm(pc);
    pc->ask.Take(w);
    pc->ask.ClassAgain(pm::MonoS(), pm::step::kParams.animeModelGapS);
    if (!pc->ask.News() || !host.Takes() || pc->later) return;
    pc->ask.Asked();
    pm::step::Since since = pc->plays.Happened(); since.drawn = true;
    pm::Choice c; pm::PlanSettings ps;
    pm_pc_cfg next = pc->cfg; next.most = MostOf(pc, next.most);
    Build(pc, next, since, pc->plays.Code(), c, ps);
    const bool will = pc->Enlarges(ps), does = pc->Enlarges(pc->ps);
    if (const pm::Extent to = EnlargedTo(pc); !will && !does && pc->ask.Wanted() && !pmpc::EnlargedStore::Fits(RoomOf(pc), { to.w, to.h, pc->outBits }, pmpc::EnlargedStore::kUsual) && pc->ask.SaysNoRoom())
        Say(pc->cfg, std::format("no enlarged pictures of {}x{}: they would leave less than {} MB of the card free for the player and other programs", to.w, to.h, pm::kVideoMemoryLeft >> 20));
    if (will == does && (!will || (ps.srTarget == pc->ps.srTarget && ps.animeSrModel == pc->ps.animeSrModel))) return;
    if (does && !will) pc->plays.Lighter(), next.most = MostOf(pc, next.most); else pc->plays.Drawn();
    char why[300] = "";
    if (Replan(pc, next, why, sizeof(why)) < 0) Say(pc->cfg, std::string("the enlarged pictures for the player's output: not changed: ") + why);
    else if (will && !pc->ask.Pinned()) pc->ask.Switched(pm::MonoS());   // the verdict was there before the wish: its next switch waits all the same
}

// what the player's own drawing does (routes[].hostDraws) is PushMPC's output for it: the player says with each picture where another one shows the film (pm_status.h)
static void OutputLook(const pm_pc* pc)
{
    if (!(pm::kRoutes[RouteOf(pc->cfg)].hostDraws & pm::settings::kStage_vision)) return;
    pm::live::Showing& live = CoreHost::Get().Live(); const bool none = pc->s.colourVision && pc->s.enable && live.Another();
    live.Lacks({ pm::settings::kTable[pm::settings::kRow_colourVision].key, none ? "output" : "" });
}

// this stream owns the core and may push. First what Auto has to take in while the file plays: a lost upscaler, a setting of the user's, a change that
// waited for another one or for a seek
static bool OwnsForPush(pm_pc* pc, char* err, size_t errsize)
{
    CoreHost& host = CoreHost::Get();
    char why[300] = "";
    if (host.Owns(pc->token)) {
        host.Live().box.Look(pc->watch.Last());   // as the last push found them: the status text's rows change nothing else
        pm_pc_cfg next = pc->later.value_or(pc->cfg);   // with what still waits, so nothing asked for is forgotten
        next.most = MostOf(pc, next.most);
        if (host.EachSecond(pc->g, pc->src, pc->real, pc->c, pc->s.preset) && Replan(pc, next, why, sizeof(why)) < 0) Say(pc->cfg, std::string("the lost upscaler is not replaced: ") + why);
        if (!host.Changing() && pc->watch.Look([&] { return UserSettings(pc->cfg); })) {
            if (const pm::VrrMode vrr = pc->watch.Last().vrr; vrr != pc->s.vrr) {   // SDR or HDR stays: the player was told of it
                const pm::Display old = std::exchange(pc->real, ResolveDisplay(pm::QueryDisplay(static_cast<HWND>(pc->cfg.window), vrr, pc->g.nvidia()), true, vrr, pc->cfg.display_hz, -1, pc->cfg.fullscreen ? 1 : 0));
                pc->real.hdr = old.hdr; pc->real.hdrRead = old.hdrRead;
                pc->plays.Screen(pc->real.refreshHz, pc->real.vrr);
            }
            ++pc->userChanges; pc->news = true; pc->ask.User();
            if (pc->toldUser) next.most = 0;   // everything a late film gave up starts over
            pc->plays.User(pc->watch.Last().preset);
            if (Replan(pc, next, why, sizeof(why), &pc->watch.Last()) < 0) Say(pc->cfg, (host.Answers() ? "the changed setting waits for the next seek or file: " : "the changed setting waits for pushcore: ") + std::string(why));
        }
        if (pc->later && host.Takes() && (!pc->atSeek || !pc->pushed)) (void)Replan(pc, next, why, sizeof(why), &pc->watch.Last());
        // a late film gave something up or has it back, or the film broke: what its pictures cost now says which count it gets. A change that was refused waits for the next seek
        const bool gave = pc->told && pc->plays.Moved(), broke = pc->asks && pc->plays.Happened().broke, waits = pc->later && pc->atSeek && pc->pushed;
        if (host.Takes() && !waits && (broke || gave) && Replan(pc, next, why, sizeof(why)) < 0) Say(pc->cfg, std::string("Auto again at a break, or for a late film: not made: ") + why);
        WishLook(pc); OutputLook(pc);
        if (pc->zc && pc->stale && !host.Changing()) { pc->zc->srv.clear(); pc->stale = false; }
    }
    if (!host.Owns(pc->token)) { SetErr(err, errsize, "pushcore was taken over by another instance"); return false; }
    return true;
}

extern "C" int pm_pc_update(pm_pc* pc, const pm_pc_cfg* cfgIn, char* err, size_t errsize)
{
    if (!pc) { SetErr(err, errsize, "no instance"); return -1; }
    pm_pc_cfg cfg;
    std::string e;
    if (!ReadCfg(cfgIn, cfg, e)) { SetErr(err, errsize, e); return -1; }
    const pm_pc_cfg& o = pc->cfg;
    if (cfg.width != o.width || cfg.height != o.height || cfg.bits != o.bits || cfg.sr != o.sr ||
        (cfg.sr && (cfg.out_width != o.out_width || cfg.out_height != o.out_height))) {
        SetErr(err, errsize, "the stream or its output differs from the open's: open again"); return -1;
    }
    // what may change: the measured content and the caller's own switches; real_out too (a caller that turns held
    // frames on once the picture is measured as drawn: its real frames come from pushcore from the next picture on)
    pm_pc_cfg next = o;
    next.content_class = cfg.content_class; next.content_cg = cfg.content_cg; next.anime_model = cfg.anime_model;
    next.held_frames = cfg.held_frames; next.deband = cfg.deband; next.held_wait = cfg.held_wait;   // measure stays the open's
    next.real_out = cfg.real_out;
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    next.most = MostOf(pc, cfg.most);
    if (!host.Owns(pc->token)) { SetErr(err, errsize, "pushcore was taken over by another instance"); return -1; }
    if (cfg.film != o.film) {   // the next film: what it costs and what is said of it is its own, and nothing the last one gave up counts for it
        pc->cfg.film = next.film = cfg.film;
        pc->costs = host.CostsOf(pc->g); host.Film(pc->costs, pc->g, FilmOf(pc));
        pc->plays.Open("", pc->s.preset, pm::MonoS()); pc->plays.Rate(pc->src.fps); pc->plays.Screen(pc->real.refreshHz, pc->real.vrr);
        NextFilm(pc);
    }
    if (pc->ask.Wish().width && next.content_class == pushmpc::content::kDrawn && next.content_class != o.content_class) pc->plays.Drawn();   // the upscaler may take pictures now (count.h)
    const bool did = pc->Enlarges(pc->ps), classNew = next.content_class != o.content_class || next.content_cg != o.content_cg;
    const int r = Replan(pc, next, err, errsize);
    if (classNew && pc->Enlarges(pc->ps) != did) pc->ask.Switched(pm::MonoS());
    return r;
}

// P416: the one reopen at the first "drawn" verdict (pm_pushcore.h pm_pc_reopen_drawn). The open ran without pushcore's
// upscaler (sr 0: the player's own upscaler, the right one for live action); once the picture is measured as drawn the
// same instance is opened again with sr 1 at the caller's output size, Auto's anime upscaler and the preset's frame
// generation step, never above the open's. Only when that decision runs the anime upscaler; else nothing is touched.
extern "C" int pm_pc_reopen_drawn(pm_pc* pc, const pm_pc_cfg* cfgIn, int* kOut, char* err, size_t errsize)
{
    if (kOut) *kOut = pc ? pc->k : 1;
    if (!pc || pc->measureOnly) { SetErr(err, errsize, "no instance"); return -1; }
    pm_pc_cfg cfg;
    std::string e;
    if (!ReadCfg(cfgIn, cfg, e)) { SetErr(err, errsize, e); return -1; }
    const pm_pc_cfg& o = pc->cfg;
    if (cfg.width != o.width || cfg.height != o.height || cfg.bits != o.bits || cfg.fps_num != o.fps_num || cfg.fps_den != o.fps_den ||
        cfg.matrix != o.matrix || cfg.transfer != o.transfer || cfg.primaries != o.primaries || cfg.range != o.range) {
        SetErr(err, errsize, "the source differs from the open's: open again"); return -1;
    }
    if (!cfg.sr) { SetErr(err, errsize, "the reopen is for pushcore's upscaler (sr 1 with the output size)"); return -1; }
    // P431: an sr 1 open without the anime upscaler (Kodi: pushcore's upscaler at the screen size, the driver's Video Super
    // Resolution until the drawn verdict) is reopened too, at the caller's output size; once the anime upscaler runs, or
    // after one reopen, nothing is done
    if (pc->reopened || (o.sr && pc->ps.sr && pc->ps.srMethod == PUSHCORE_SR_METHOD_PMML)) {
        SetErr(err, errsize, "the anime upscaler runs already or the stream was reopened (the reopen is once per stream)"); return 1;
    }
    // what the reopen changes: the upscaler and its size, the measured content, the caller's drawn switches; the rest
    // (the user's settings as read at the open, measuring, the display) stays the open's
    pm_pc_cfg next = o;
    next.sr = 1; next.out_width = cfg.out_width; next.out_height = cfg.out_height; next.real_out = 1;
    next.anime_model = cfg.anime_model; next.content_class = cfg.content_class; next.content_cg = cfg.content_cg;
    next.held_frames = cfg.held_frames; next.deband = cfg.deband; next.held_wait = cfg.held_wait;
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    next.most = MostOf(pc, cfg.most);
    if (!host.Owns(pc->token)) { SetErr(err, errsize, "pushcore was taken over by another instance"); return -1; }
    pm::Choice c;
    pm::PlanSettings ps;
    Build(pc, next, { .open = true }, pc->plays.Code(), c, ps, true);   // first decision at the new size, the multiplier never above the open's
    if (!(ps.sr && ps.srMethod == PUSHCORE_SR_METHOD_PMML)) {
        const std::string why = c.animeSrNote.empty() ? std::string("Auto picks no anime upscaler for this picture") : Narrow(c.animeSrNote);
        SetErr(err, errsize, "not reopened, the open keeps running: " + why);
        Say(next, "reopen at the drawn verdict: not reopened (" + why + ")");
        return 1;
    }
    const bool same = cfg.out_width == pc->ow && cfg.out_height == pc->oh;
    if (!same && !host.Answers()) { SetErr(err, errsize, "pushcore does not answer"); return -1; }
    if (same && !InPlace(pc)) {   // the output keeps its size: a change like any other, nothing stops
        int r = 0; const bool waits = pc->later.has_value();
        if (host.Changing()) Queue(pc, next, ps, true); else r = Apply(pc, next, c, ps, pc->s, e);
        if (r < 0) { if (!waits) pc->later.reset(); SetErr(err, errsize, e); return r; }   // refused is refused: the caller may ask again
        pc->reopened = true;
        SetErr(err, errsize, "the new graph takes over while the running one plays on");
        Say(next, "reopen at the drawn verdict: " + std::string(err ? err : ""));
        if (kOut) *kOut = pc->k;
        return 0;
    }
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    const pm::PlanSettings oldPs = pc->ps; const pm::Choice oldC = pc->c; const pm_pc_cfg oldCfg = pc->cfg;
    const int oldK = pc->k;
    host.Release(pc->token);
    pc->pending = false; pc->later.reset();
    pc->ps = ps; pc->c = c; pc->cfg = next;
    Reuse how = Reuse::Open; double ms = 0;
    bool ok = AcquireFor(pc, how, ms, e);
    const PushCoreOutputInfo oi = ok ? host.OutInfo() : PushCoreOutputInfo{};
    if (ok && ((oi.width & 1) || (oi.height & 1) || oi.width < 16 || oi.height < 16)) {
        ok = false; e = std::format("pushcore output {}x{} cannot be handed out as 4:2:0", oi.width, oi.height); host.Release(pc->token);
    }
    if (ok && (oi.hdrOutput != 0) != pc->outHdr) { ok = false; e = "the pictures would change between SDR and HDR"; host.Release(pc->token); }
    std::unique_ptr<Zc> nz;
    if (ok && pc->zc) {   // the zero-copy conversion target at the new output size, swapped in only once it exists
        nz = std::make_unique<Zc>();
        if (!ZcSetup(*nz, *pc, host.Device(), oi.width, oi.height, e)) { ok = false; e = "zero copy: " + e; host.Release(pc->token); }
    }
    if (ok && !OutAs(pc, !pc->zc, e)) {
        ok = false; e = "egress: " + e; host.Release(pc->token);
    }
    if (!ok) {
        // back to what ran (the core reloads with it); the caller keeps playing as opened
        pc->ps = oldPs; pc->c = oldC; pc->cfg = oldCfg;
        std::string e2;
        if (!AcquireFor(pc, how, ms, e2)) { SetErr(err, errsize, "reopen failed (" + e + ") and the open settings did not come back: " + e2); return -2; }
        (void)OutAs(pc, !pc->zc, e2);
        pc->runs = pc->ps; pc->k = GraphK(pc); pc->pushed = 0;
        SetErr(err, errsize, "reopen not applied: " + e);
        Say(next, "reopen at the drawn verdict failed, the open settings run again: " + e);
        return -1;
    }
    if (nz) { delete pc->zc; pc->zc = nz.release(); }
    pc->reopened = true;
    pc->ow = oi.width; pc->oh = oi.height;
    pc->runs = pc->ps; pc->k = GraphK(pc); pc->pushed = 0;
    NewGraph(pc, true);
    Hook(pc);   // the zero-copy objects are new
    QueryPerformanceCounter(&t1);
    const double wall = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
    // warm: the same stream key (source, display, adapter) with other settings = setSettings + reload on the loaded core;
    // cold: the core closed and opened again (a reload pushcore refused, or another stream key)
    const bool warm = how == Reuse::Reload || how == Reuse::Live || how == Reuse::Flush;
    Describe(pc, ReuseName(how), ms, pc->zc != nullptr);
    const std::string sum = std::format("reopened {} ({}): {:.1f} ms in the host, {:.1f} ms in all; x{} -> x{}; output {}x{}",
                                        warm ? "warm" : "cold", ReuseName(how), ms, wall, oldK, pc->k, pc->ow, pc->oh);
    Say(next, "reopen at the drawn verdict: " + sum + "; " + pc->describe);
    SetErr(err, errsize, sum);
    if (kOut) *kOut = pc->k;
    return 0;
}

// SDR to HDR as decided: the method and the curve's numbers for the window's screen
static pm_pc_hdr_info HdrOf(const pm_pc* pc)
{
    const pm::hdr::SdrCurve k = pm::CurveOf(pc->s, pc->c, float(pc->light.peakNits), float(pc->light.fullFrameNits));
    return { sizeof(pm_pc_hdr_info), !pc->c.hdr ? PM_PC_HDR_OFF : pc->c.hdrItm ? PM_PC_HDR_CURVE : PM_PC_HDR_RTX, k.gamma, k.white, k.gain, k.average };
}
// the light of the HDR10 pictures handed out (made from an ordinary video; else off)
static pm_pc_hdr_info LightOf(const pm_pc* pc)
{
    if (!pc->outHdr || pc->src.hdr) return { sizeof(pm_pc_hdr_info) };
    pm_pc_hdr_info i = HdrOf(pc);
    if (i.method == PM_PC_HDR_RTX) { i.gain = std::max(0.0f, float(pc->c.rtxHdrPeak) / i.white - 1.0f); i.average = 0.0f; }   // its own peak, no limiter
    return i;
}

extern "C" int pm_pc_output(pm_pc* pc, pm_pc_info* info)
{
    constexpr size_t kFirst = offsetof(pm_pc_info, hdr);   // pm_pc_info as first shipped
    if (!pc || !info || info->struct_size < kFirst) return -1;
    pm_pc_info i = {};
    i.struct_size = std::min<uint32_t>(info->struct_size, sizeof(i));
    i.width = pc->ow; i.height = pc->oh; i.k = pc->k;
    // what runs (stats), not the settings. An instance that only looks has no core to ask; VLC's output asks one for each picture, on a thread beside the filter's. Any other waits its turn, as every call here
    RunningSr run{}; if (!pc->measureOnly) { const std::lock_guard<std::mutex> lk(CoreHost::Get().Lock()); run = SrRunning(pc); i.recoloured = Recoloured(pc); }
    i.sr = pc->ps.sr ? 1 : 0; i.sr_method = run.method; i.anime_model = run.anime;
    i.held_frames = pc->ps.heldFrames; i.animation_mode = pc->ps.animationMode; i.hold_flags = pc->ps.holdFlags;
    i.deband = pc->ps.deband ? 1 : 0; i.deband_strength = pc->ps.debandStrength;
    i.real_out = pc->realOut() ? 1 : 0;
    i.content_class = pc->cfg.content_class; i.content_cg = pc->cfg.content_cg;
    i.updates = pc->updates;
    i.measured_class = pc->measuredClass; i.measured_cg = pc->measuredCg;
    i.hdr = LightOf(pc);
    i.count_auto = ViewOf(pc, pc->cfg).smoother == pm::kAuto; i.most = pc->later && !pc->atSeek ? pc->later->most : pc->cfg.most;
    static_assert(PM_PC_LATE_MOST == pm::kLateHeld); i.late = std::max(pm::LateBy(pc->ps), pm::LateBy(pc->runs));
    i.anime_waits = pc->cfg.anime_model >= 0 && AnimeGiven(pc, pc->plays.Code());
    i.user_changes = pc->userChanges; pc->toldUser |= info->struct_size >= offsetof(pm_pc_info, user_changes) + sizeof(i.user_changes);
    std::memcpy(info, &i, i.struct_size);
    return 0;
}

extern "C" int pm_pc_push(pm_pc* pc, const pm_pc_planes* src, int64_t pts100ns, int discontinuity, char* err, size_t errsize)
{
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    if (!OwnsForPush(pc, err, errsize)) return -1;
    if (pc->zc) { SetErr(err, errsize, "this instance takes textures (pm_pc_push_d3d11)"); return -1; }
    pc->cur = PlaneView{};
    for (int i = 0; i < 3; ++i) { pc->cur.data[i] = src->data[i]; pc->cur.stride[i] = src->stride[i]; }
    pc->cur.width = pc->w; pc->cur.height = pc->h; pc->cur.bits = pc->bits;
    std::string e;
    host.pairK = pc->pairK;
    const bool ok = host.Submit(0, pts100ns, discontinuity != 0, e);
    pc->cur = PlaneView{};
    if (!ok) { SetErr(err, errsize, e); return host.Full() ? PM_PC_BUSY : -1; }
    pc->pushed++;
    return 0;
}

extern "C" int pm_pc_push_d3d11(pm_pc* pc, void* texture, unsigned slice, int64_t pts100ns, int discontinuity, char* err, size_t errsize)
{
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    if (!OwnsForPush(pc, err, errsize)) return -1;
    if (!pc->zc) { SetErr(err, errsize, "this instance takes planes (pm_pc_push)"); return -1; }
    pc->zc->curTex = static_cast<ID3D11Texture2D*>(texture); pc->zc->curSlice = slice;
    std::string e;
    host.pairK = pc->pairK;
    const bool ok = host.Submit(0, pts100ns, discontinuity != 0, e);
    pc->zc->curTex = nullptr;
    if (!ok) { SetErr(err, errsize, e); return host.Full() ? PM_PC_BUSY : -1; }
    pc->pushed++;
    if (pc->cfg.measure && pc->cdState >= 0) {   // ContentDetect on the same texture
        if (pc->cdState == 0) {
            std::string why;
            pc->cdState = pc->cdGpu.Init(host.Device(), pc->w, pc->h, pc->bits > 8, pc->cfg.range != 2, why) ? 1 : -1;
            Say(pc->cfg, pc->cdState > 0 ? std::string("content measured on the GPU (the player's textures: the cells and the image model's thumbnail)") : "VLC: content not measured: " + why);
            if (pc->cdState > 0) { pc->cdTap = std::make_unique<pme::ContentTap>(); pc->cdTap->Tell(host.Notes()); }
        }
        if (pc->cdState > 0) {
            pc->cdGpu.Record(host.Context(), [&] { return host.Mine(); }, static_cast<ID3D11Texture2D*>(texture), slice, double(pts100ns) / 1e7, discontinuity != 0, *pc->cdTap);
            const pme::ContentTap::Snapshot sn = pc->cdTap->Poll();
            pc->measuredClass = sn.cls; pc->measuredCg = sn.cg ? 1 : 0;
        }
    }
    return 0;
}

extern "C" int pm_pc_work(pm_pc* pc, int work, double ms)
{
    namespace el = pm::measure::element;
    static_assert(PM_PC_WORK_COPY == el::Ingress && PM_PC_WORK_LOOK == el::PictureLook, "the header's numbers are the account's");
    CoreHost& host = CoreHost::Get();
    if (!pc || !host.Owns(pc->token) || (work != el::Ingress && work != el::PictureLook) || !(ms > 0)) return -1;
    host.Notes()->Work(el::Element(work), ms);
    return 0;
}

extern "C" int pm_pc_poll(pm_pc* pc, uint32_t timeout_ms, pm_pc_dest_fn dest, pm_pc_done_fn done, void* user, char* err, size_t errsize)
{
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    if (!host.Owns(pc->token)) { SetErr(err, errsize, "pushcore was taken over by another instance"); return -1; }
    if (pc->zc) { SetErr(err, errsize, "this instance hands out textures (pm_pc_poll_d3d11)"); return -1; }
    pc->dest = dest; pc->done = done; pc->user = user; pc->handed = 0;
    std::vector<Out<void*>> out;
    std::string e;
    const bool ok = host.Poll(timeout_ms, out, e);
    pc->dest = nullptr; pc->done = nullptr; pc->user = nullptr;
    if (!ok) { SetErr(err, errsize, e); return -1; }
    return int(out.size());   // every frame polled (real ones are returned to pushcore at once)
}

extern "C" int pm_pc_poll_d3d11(pm_pc* pc, uint32_t timeout_ms, pm_pc_dest_tex_fn dest, pm_pc_done_fn done, void* user, char* err, size_t errsize)
{
    CoreHost& host = CoreHost::Get();
    if (!pc->zc) { SetErr(err, errsize, "this instance hands out planes (pm_pc_poll)"); return -1; }
    // the host's lock is not held while waiting: poll without a wait, sleep outside it
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        std::vector<Out<void*>> out;
        std::string e;
        bool ok;
        {
            std::lock_guard<std::mutex> lk(host.Lock());
            if (!host.Owns(pc->token)) { SetErr(err, errsize, "pushcore was taken over by another instance"); return -1; }
            pc->zc->dest = dest; pc->done = done; pc->user = user; pc->handed = 0;
            ok = host.Poll(0, out, e);
            pc->zc->dest = nullptr; pc->done = nullptr; pc->user = nullptr;
        }
        if (!ok) { SetErr(err, errsize, e); return -1; }
        if (!out.empty() || GetTickCount64() >= deadline) return int(out.size());
        pm::ShortWait();
    }
}

extern "C" int pm_pc_copy_d3d11(pm_pc* pc, void* src, unsigned src_slice, void* dst, unsigned dst_slice)
{
    if (!pc || !pc->zc || !src || !dst) return -1;
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    const auto mine = host.Mine();
    auto* s = static_cast<ID3D11Texture2D*>(src); auto* d = static_cast<ID3D11Texture2D*>(dst);
    D3D11_TEXTURE2D_DESC sd = {}, dd = {};
    s->GetDesc(&sd); d->GetDesc(&dd);
    if (sd.Format != dd.Format || src_slice >= sd.ArraySize || dst_slice >= dd.ArraySize) return -1;
    const D3D11_BOX box = { 0, 0, 0, std::min(sd.Width, dd.Width) & ~1u, std::min(sd.Height, dd.Height) & ~1u, 1 };
    pm_enlarged_drop(d);   // an older picture's
    host.Context()->CopySubresourceRegion(d, D3D11CalcSubresource(0, dst_slice, dd.MipLevels), 0, 0, 0,
                                          s, D3D11CalcSubresource(0, src_slice, sd.MipLevels), &box);
    return 0;
}

extern "C" int pm_pc_stand_d3d11(pm_pc* pc, void* src, unsigned src_slice, void* dst, unsigned dst_slice, char* err, size_t errsize)
{
    if (!pc || !pc->zc || !src || !dst) { SetErr(err, errsize, "no pictures of the core's here"); return -1; }
    std::lock_guard<std::mutex> lk(CoreHost::Get().Lock());
    const auto mine = CoreHost::Get().Mine();
    const pm_pc_hdr_info l = LightOf(pc); const pm::vision::Wish eyes = Recoloured(pc) ? pm::vision::WishOf(pc->ps.colourVision) : pm::vision::Wish{};
    pm::hdr::SdrCurve c;
    c.gamma = l.gamma; c.white = l.white; c.gain = l.gain; c.average = l.average;
    std::string e;
    const bool curve = l.method != PM_PC_HDR_OFF; Zc& z = *pc->zc; ComPtr<ID3D11Device> dev; z.ctx->GetDevice(&dev);
    ID3D11ShaderResourceView* made = StandFor(z, *pc, dev.Get(), pc->ow, pc->oh, curve, eyes.On(), e) ? z.stand.Draw(pc->zc->ctx.Get(), static_cast<ID3D11Texture2D*>(src), src_slice, pm::HandedOut(pc->cfg.matrix, pc->cfg.range, false),
                                                       curve ? &c : nullptr, z.standSeen.made ? eyes : pm::vision::Wish{}, pc->src.hdr ? pm::Light::Pq : pm::Light::Sdr, e) : nullptr;
    if (made && ZcInto(pc, made, { pc->ow, pc->oh }, static_cast<ID3D11Texture2D*>(dst), dst_slice, e)) return 0;
    SetErr(err, errsize, e);
    return -1;
}

extern "C" int pm_pc_flush(pm_pc* pc)
{
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    if (!host.Owns(pc->token)) return -1;
    std::string e;
    pc->pushed = 0;
    if (pc->zc) pc->zc->enlarged.Seen();   // the player dropped them: that nobody looked says nothing
    pc->plays.Seek(pm::MonoS()); NewGraph(pc, false);
    return host.Flush(e) ? 0 : -1;
}

extern "C" int pm_pc_alone(pm_pc* pc)
{
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    return pc && host.Owns(pc->token) && host.Alone() ? 1 : 0;
}

extern "C" int pm_pc_came(pm_pc* pc, int64_t pts100ns, int came, double waited_ms)
{
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    if (!pc || pc->measureOnly || !host.Owns(pc->token) || !(waited_ms >= 0)) return -1;
    pc->told = true;
    if (!host.Takes() || pc->pending) return 0;   // another graph is on its way: its pictures are judged once it runs
    pc->plays.Came(came != 0, pm::MonoS(), pts100ns, waited_ms);
    const auto gives = pc->plays.Look(pm::MonoS(), pc->c, pc->asks && ViewOf(pc, pc->cfg).smoother == pm::kAuto, [&] { host.CatchUp(pc->token); }, [&](int most, int code, bool beside) {
        pm_pc_cfg next = pc->cfg; next.most = most;
        pm::Choice c; pm::PlanSettings ps; Build(pc, next, { .open = !beside }, code, c, ps);
        return c;
    });
    return gives == pm::step::PlayingFilm::Gives::Nothing ? 0 : 1;   // made with the next picture pushed (OwnsForPush)
}

extern "C" int pm_pc_broke(pm_pc* pc, const char* what)
{
    std::lock_guard<std::mutex> lk(CoreHost::Get().Lock());
    if (!pc || pc->measureOnly) return -1;
    pc->plays.Seek(pm::MonoS(), what ? what : "a break");
    return 0;
}

static std::mutex s_status;   // between the thread that asks for the box and the one that closes
extern "C" int pm_pc_status(const pm_status_ask* ask, pm_status_put_fn put, void* user)
{
    if (!ask || ask->struct_size < pm::kLeastAsk || !put) return -1;
    const std::lock_guard<std::mutex> l(s_status);
    CoreHost& host = CoreHost::Get();
    return host.Busy() ? pm::GiveStatus(host.Live(), *ask, put, user) : -1;
}

extern "C" void pm_pc_close(pm_pc* pc)
{
    if (!pc) return;
    if (pc->measureOnly) { delete pc; return; }   // never took the core
    {
        CoreHost& host = CoreHost::Get();
        std::lock_guard<std::mutex> lk(host.Lock());
        if (pc->zc && pc->zc->enlarged.Most()) Say(pc->cfg, std::format("enlarged pictures: at most {} at once, {} still on their way to the player's output", pc->zc->enlarged.Most(), pc->zc->enlarged.OnTheirWay()));
        host.Release(pc->token);   // the core stays warm for the next file
        const std::lock_guard<std::mutex> shown(s_status);
        if (!host.Busy()) host.Live().box.Stop();   // a picture asked for the box while the core was given back
    }
    delete pc->zc;
    delete pc;
}

extern "C" const char* pm_pc_describe(pm_pc* pc)
{
    if (!pc) return "";
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    pc->said = pc->describe + (host.Owns(pc->token) ? host.LostStatus() : std::string());
    return pc->said.c_str();
}

// ---- sharing the process's one pushcore (pm_pushcore.h: pm_pc_decide, pm_pc_busy, pm_pc_measure_*)
extern "C" int pm_pc_decide(const pm_pc_cfg* cfgIn, int* kOut, char* err, size_t errsize)
{
    if (kOut) *kOut = 1;
    pm_pc_cfg cfgv;
    std::string e;
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    if (!LoadFor(cfgIn, cfgv, e)) { SetErr(err, errsize, e); return -1; }
    auto pc = std::make_unique<pm_pc>();
    Prepare(pc.get(), &cfgv);
    const int k = int(std::clamp<uint32_t>(pc->ps.multiplier, 1, PUSHCORE_MAX_MULTIPLIER));
    if (kOut) *kOut = k;
    SetErr(err, errsize, "Auto: " + FgWords(uint32_t(k), *pc));
    Say(cfgv, "decided without opening: " + FgWords(uint32_t(k), *pc));
    return k == 1 && pc->ownWork() ? 1 : 0;
}

extern "C" int pm_pc_hdr(const pm_pc_cfg* cfgIn, pm_pc_hdr_info* out, char* err, size_t errsize)
{
    pm_pc_cfg cfg;
    std::string e;
    CoreHost& host = CoreHost::Get();
    std::lock_guard<std::mutex> lk(host.Lock());
    if (!out || out->struct_size < sizeof(*out)) { SetErr(err, errsize, "no room for the answer"); return -1; }
    if (!Allowed(cfgIn, cfg, e)) { SetErr(err, errsize, e); return -1; }
    if (pm::LoadSettings().hdrMethod == pm::HdrMethod::Rtx && !LoadFor(cfgIn, cfg, e)) Say(cfg, "RTX Video HDR not asked for: " + e);   // the curve needs no core
    auto pc = std::make_unique<pm_pc>();
    Prepare(pc.get(), &cfg, true);
    *out = HdrOf(pc.get());
    const char* fixed = pc->s.sdrToHdr != pm::kOff ? pm::RouteCannot(RouteOf(cfg), pm::settings::kRow_sdrToHdr, AnswersOf(cfg)) : nullptr;   // the route's reason, where the user did not choose Off
    const std::string said = fixed ? std::string("off, ") + fixed : Narrow(pc->c.hdrNote);
    SetErr(err, errsize, said);
    Say(cfg, "SDR to HDR " + said);
    return 0;
}

// Auto's anime upscaler against a frame generation step, by the preset (pm_pushcore.h pm_pc_anime_step): the open's
// inputs with the picture measured as drawn (as Build), answered by the shared pm::AnimeStepKept under the user's preset
// (decide.h: only a step the anime upscaler gave way to says no, in the preset's own name).
extern "C" int pm_pc_anime_step(pm_pc* pc, char* err, size_t errsize)
{
    if (!pc) { SetErr(err, errsize, "no instance"); return -1; }
    pm::Source src = pc->src;
    src.contentClass = pushmpc::content::kDrawn; src.contentCg = false; src.contentConf = 1.0f;
    const pm::Settings s = ViewOf(pc, pc->cfg);
    const std::wstring kept = pm::AnimeStepText(s, pm::AnimeStepKept(s, src, pc->real, pc->costs, pc->g));
    if (!kept.empty()) SetErr(err, errsize, Narrow(kept));
    return kept.empty() ? 1 : 0;
}

extern "C" int pm_pc_busy(void) { return CoreHost::Get().Busy() ? 1 : 0; }
extern "C" int pm_pc_lack(char* lack, size_t n)
{
    const bool away = pm::EnginesAway::Is(pm::BoundedCore::kName);
    SetErr(lack, n, away ? pm::live::LackText(pm::live::EngineAway()) : ""); return away ? 1 : 0;
}

extern "C" pm_pc* pm_pc_measure_open(const pm_pc_cfg* cfgIn, void* device, void* mutex, char* err, size_t errsize)
{
    pm_pc_cfg cfg;
    std::string e;
    if (!device) { SetErr(err, errsize, "no D3D11 device"); return nullptr; }
    if (!ReadCfg(cfgIn, cfg, e)) { SetErr(err, errsize, e); return nullptr; }
    if (cfg.width < 16 || cfg.height < 16) { SetErr(err, errsize, "pm_pushcore: no source size"); return nullptr; }
    auto* dev = static_cast<ID3D11Device*>(device);
    auto pc = std::make_unique<pm_pc>();
    pc->cfg = cfg; pc->cfg.core_dir = nullptr;
    pc->w = cfg.width; pc->h = cfg.height; pc->bits = cfg.bits;
    pc->measureOnly = true;
    pc->mlock.SetMutex(static_cast<HANDLE>(mutex));
    dev->GetImmediateContext(&pc->mctx);
    std::string why;
    if (!pc->mctx || !pc->cdGpu.Init(dev, pc->w, pc->h, pc->bits > 8, cfg.range != 2, why)) {
        SetErr(err, errsize, "content not measured: " + (why.empty() ? std::string("no immediate context") : why)); return nullptr;
    }
    pc->cdTap = std::make_unique<pme::ContentTap>();
    pc->cdState = 1;
    pc->describe = std::format("ContentDetect alone on the player's device ({}x{}, {}-bit)", pc->w, pc->h, pc->bits);
    Say(cfg, "content measured on the GPU without pushcore (the player's textures: the cells and the image model's thumbnail)");
    return pc.release();
}

extern "C" int pm_pc_measure_push(pm_pc* pc, void* texture, unsigned slice, int64_t pts100ns, int discontinuity, char* err, size_t errsize)
{
    if (!pc || !pc->measureOnly || !pc->cdTap) { SetErr(err, errsize, "not a measuring instance (pm_pc_measure_open)"); return -1; }
    if (!texture) { SetErr(err, errsize, "no texture"); return -1; }
    pc->cdGpu.Record(pc->mctx.Get(), [&] { return pc->mlock.Mine(); }, static_cast<ID3D11Texture2D*>(texture), slice, double(pts100ns) / 1e7, discontinuity != 0, *pc->cdTap);
    const pme::ContentTap::Snapshot sn = pc->cdTap->Poll();
    pc->measuredClass = sn.cls; pc->measuredCg = sn.cg ? 1 : 0;
    return 0;
}
