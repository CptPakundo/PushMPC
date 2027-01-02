// gpu_test, what leaves the portable GPU engine (engines/gpu): `gpu_test --tool pictures` says it as hashes; module hdr: an ordinary film shown in HDR (Config::hdr), every way out of the engine
// against the processor's form of the curve, module seen: Colour vision assist (Config::seen), alone and behind it, against the truth in doubles, and the curve and the limiter's sums against the Windows core's own stage
#ifdef _WIN32
#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>
#endif
#include <array>
#include <deque>
#include "../support/gpu_stand.h"
#include "../support/areas_golden.h"
#include "../support/grain_slow.h"
#include "../support/seen_film.h"
#include "../support/seen_hard.h"
#include "../../engines/gpu/grain_front.h"
#include "../../logic/hdr/sdr_to_hdr10.h"
#include "../../routes/vlc/display/tests/sdr_curve_figures.h"
#ifdef _WIN32
#include "d3d11_built.h"   // the core's shaders, for Direct3D (engine/shaders/d3d11.cmake)
#endif

// what the engine hands out, as hashes: every way out of it, over depths, layouts, sizes and what is laid over a picture. For a change that must leave each byte as it was: run before it and after it, on one card
static uint64_t HashOf(const void* data, size_t n, uint64_t h = 14695981039346656037ull) { for (const auto* p = static_cast<const uint8_t*>(data); n--; ++p) h = (h ^ *p) * 1099511628211ull; return h; }   // FNV-1a
LOGIC_TOOL(pictures)
{
    (void)argc; (void)argv; if (!Device()) { std::printf("gpu_test: no Vulkan device (%s)\n", g_why.c_str()); return 1; }
    const uint64_t before = Device()->ValidationErrors(); int bad = 0;
    enum Over { Bare, Grain, Boxes }; struct Way { int w, h, bits; bool one; Upscaler up; Over over; };
    std::vector<Way> ways; for (const int bits : { 8, 10 }) for (const bool one : { false, true }) for (const Upscaler up : { Upscaler::None, Upscaler::Nis, Upscaler::Fsr }) for (const Over over : { Bare, Grain, Boxes }) ways.push_back({ 448, 256, bits, one, up, over });
    for (const int bits : { 8, 10 }) for (const bool one : { false, true }) ways.push_back({ 333, 199, bits, one, Upscaler::None, Bare });   // odd
    for (const Way& way : ways) {
        Config c; c.width = way.w; c.height = way.h; c.bits = way.bits; c.semiPlanarOut = way.one; c.msbOut = way.one && way.bits > 8; c.upscaler = way.up; c.byAuto = false; if (way.up != Upscaler::None) { c.outWidth = 2 * way.w; c.outHeight = 2 * way.h; }
        c.grain.back = way.over == Grain; c.grain.allowCpu = true; if (way.over == Boxes) c.areas = { pm::areas::Read(areas_golden::kLists[0]).value_or(pm::areas::List{}) };
        const std::string name = pm::Printed("%dx%d %d bit %s %s%s", way.w, way.h, way.bits, way.one ? "interleaved" : "planar", UpscalerName(way.up), way.over == Grain ? ", grain" : way.over == Boxes ? ", boxes" : "");
        for (const bool card : { false, true }) {   // card: the finished pictures stay there (Export)
            c.deviceReadback = card; Engine e; std::string err; int s[2] = {}; PairStats st; pm::grain::Back lost; for (double& a : lost.amount) a = 3; lost.w = uint32_t(way.w); lost.h = uint32_t(way.h);
            bool ok = MakeEngine(e, c, err) && (way.over != Grain || e.PutsBack());
            for (int i = 0; ok && i < 2; ++i) { Pic p = Make(way.w, way.h, way.bits, 3.5 * i, 1.25 * i); for (int q = 1; q < 3; ++q) for (size_t k = 0; k < p.p[q].size(); ++k) p.p[q][k] = uint16_t((k * size_t(q + 2) + size_t(i) * 5) % (size_t(1) << way.bits));
                YuvView v = p.View(); v.at = 400000 * i; ok = (s[i] = e.Upload(v, err)) >= 0; if (ok) e.GivesBack(v.at, lost); }
            const int pair = ok ? e.Estimate(s[0], s[1], -1, st, err) : -1; ok = pair >= 0; if (!ok) { std::printf("%s: FAILED %s\n", name.c_str(), err.c_str()); ++bad; continue; }
            const OutputLayout l = e.Layout(); const int ow = e.OutWidth(), oh = e.OutHeight(), cw = (ow + 1) / 2, ch = (oh + 1) / 2; std::printf("%s%s: rows %d %d at %llu %llu of %llu;", name.c_str(), card ? ", on the card" : "", l.pitchY, l.pitchC, (unsigned long long)l.offU, (unsigned long long)l.offV, (unsigned long long)l.stride);
            Buffer host; if (card) ok = Device()->CreateBuffer(l.stride, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, host, err);
            const auto say = [&](const char* what, uint64_t h) { std::printf(" %s %016llx", what, (unsigned long long)h); };
            const auto rows = [&](const uint8_t* at) { uint64_t h = 14695981039346656037ull; const OutputLayout w = l; const auto plane = [&](uint64_t off, int pitch, size_t row, int n) { for (int y = 0; y < n; ++y) h = HashOf(at + off + size_t(y) * size_t(pitch), row, h); };
                const size_t bps = way.bits > 8 ? 2 : 1; plane(0, w.pitchY, size_t(ow) * bps, oh); plane(w.offU, w.pitchC, size_t(cw) * bps * (way.one ? 2 : 1), ch); if (!way.one) plane(w.offV, w.pitchC, size_t(cw) * bps, ch); return h; };
            for (int mode = -1; ok && mode < 4; ++mode) {   // -1: the film's own picture
                static constexpr const char* kSay[] = { "film", "made", "cut A", "cut B", "blend" }; int out = -1; uint64_t tk = 0;
                ok = (mode < 0 ? e.Real(s[1], out, tk, err) : e.Generate(pair, 0.5f, mode, out, tk, err)) && e.Wait(tk, err); if (!ok) break;
                if (card) {
                    ok = e.Export(out, [&](VkCommandBuffer cb, const OutSource& from, std::string&) { const VkBufferCopy all{ from.offset, 0, l.stride }; vkCmdCopyBuffer(cb, from.buffer, host.buf, 1, &all); return true; }, {}, tk, err) && e.Wait(tk, err);
                    if (ok) say(kSay[mode + 1], rows(static_cast<const uint8_t*>(host.map))); continue; }
                const size_t bps = way.bits > 8 ? 2 : 1; std::vector<uint8_t> y(size_t(ow) * size_t(oh) * bps), u(size_t(cw) * size_t(ch) * bps * (way.one ? 2 : 1)), v(way.one ? 0 : u.size()); YuvOut to;
                to.data[0] = y.data(); to.data[1] = u.data(); to.data[2] = v.data(); to.stride[0] = ptrdiff_t(size_t(ow) * bps); to.stride[1] = to.stride[2] = ptrdiff_t(size_t(cw) * bps * (way.one ? 2 : 1)); e.Read(out, to);
                say(kSay[mode + 1], HashOf(v.data(), v.size(), HashOf(u.data(), u.size(), HashOf(y.data(), y.size()))));
            }
            if (const uint64_t align = card ? 0 : e.HostImportAlignment(); ok && align) {   // written in place
                const uint64_t size = (l.stride + align - 1) / align * align; std::vector<uint8_t> raw(size_t(size + align)); uint8_t* const p = raw.data() + (align - uintptr_t(raw.data()) % align) % align; const int id = e.ImportHostOutput(p, size, err); uint64_t tk = 0;
                if (id < 0) std::printf(" (no import: %s)", err.c_str());
                else { ok = e.RealInto(s[1], id, tk, err) && e.Wait(tk, err); if (ok) say("film in place", rows(p)); ok = ok && e.GenerateInto(pair, 0.5f, 0, id, tk, err) && e.Wait(tk, err); if (ok) say("made in place", rows(p)); e.ReleaseOutput(id); }
            }
            if (ok && !card) {   // the host's own commands behind it
                int out = -1; uint64_t tk = 0; uint64_t seen = 0; Buffer with; ok = Device()->CreateBuffer(l.stride, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, with, err); const auto rec = [&](VkCommandBuffer cb, const Engine::PackedDesc& d, std::string&) { const VkBufferCopy all{ d.offset, 0, l.stride }; vkCmdCopyBuffer(cb, d.buffer, with.buf, 1, &all); const uint64_t say5[] = { d.offset, d.offU, d.offV, uint64_t(d.pitchY), uint64_t(d.pitchC), uint64_t(d.width), uint64_t(d.height), uint64_t(d.cw), uint64_t(d.ch), uint64_t(d.bps) }; seen = HashOf(say5, sizeof say5); return true; };
                const auto bytes = [&] { return rows(static_cast<const uint8_t*>(with.map)); }; ok = ok && e.GenerateWith(pair, 0.5f, 0, rec, out, tk, err) && e.Wait(tk, err); if (ok) { say("made with", seen); say("its bytes", bytes()); e.ReleaseOut(out); } ok = ok && e.RealWith(s[1], rec, out, tk, err) && e.Wait(tk, err); if (ok) { say("film with", seen); say("its bytes", bytes()); e.ReleaseOut(out); } Device()->Destroy(with);
            }
            if (host.buf) Device()->Destroy(host);
            if (!ok) { std::printf(" FAILED %s", err.c_str()); ++bad; } std::printf("\n");
        }
    }
    const uint64_t ve = Device()->ValidationErrors() - before; std::printf("%zu ways, %d failed, %llu validation errors\n", ways.size() * 2, bad, (unsigned long long)ve); return bad || ve ? 1 : 0;
}

// ---- an ordinary film shown in HDR (Config::hdr) ----
#ifdef _WIN32
// the Windows core's own stage (engine/shaders/sdr_curve.hlsl) on the processor (WARP): what this engine's curve and sums are held against
class CoreStage {
public:
    explicit CoreStage(std::string& why)
    {
        const auto shader = [&](const pushmpc::shaders::Built& b, ComPtr<ID3D11ComputeShader>& s) { return SUCCEEDED(dev_->CreateComputeShader(b.code, b.size, nullptr, &s)); };
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev_, nullptr, &ctx_)) || !shader(pushmpc::shaders::built::CS_SdrCurve, curve_) || !shader(pushmpc::shaders::built::CS_SdrCurveSums, sums_)) { why = "no Direct3D 11 on the processor"; dev_.Reset(); }
    }
    bool ok() const { return dev_ != nullptr; }
    // R'G'B' in floats, four a pixel -> PQ, BT.2020, in 16 bits, which the stage writes as it does its 10
    std::vector<uint16_t> curve(const std::vector<float>& rgb, int w, int h, const pm::hdr::SdrCurve& c, float gain)
    {
        const auto to = texture(w, h, DXGI_FORMAT_R16G16B16A16_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, nullptr), back = texture(w, h, DXGI_FORMAT_R16G16B16A16_UNORM, D3D11_USAGE_STAGING, 0, nullptr); ComPtr<ID3D11UnorderedAccessView> uav; dev_->CreateUnorderedAccessView(to.Get(), nullptr, &uav);
        run(curve_.Get(), rgb, w, h, c, gain, uav.Get(), 8); ctx_->CopyResource(back.Get(), to.Get()); D3D11_MAPPED_SUBRESOURCE m{}; ctx_->Map(back.Get(), 0, D3D11_MAP_READ, 0, &m); std::vector<uint16_t> out(size_t(w) * size_t(h) * 4);
        for (int y = 0; y < h; ++y) std::memcpy(&out[size_t(y) * size_t(w) * 4], static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * 8); ctx_->Unmap(back.Get(), 0); return out;
    }
    std::array<uint32_t, 4> sums(const std::vector<float>& rgb, int w, int h, const pm::hdr::SdrCurve& c)
    {
        const std::array<uint32_t, 4> none{}; const D3D11_SUBRESOURCE_DATA zero{ none.data(), 0, 0 }; ComPtr<ID3D11Buffer> to, back; D3D11_BUFFER_DESC d{ sizeof none, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0 }; dev_->CreateBuffer(&d, &zero, &to);
        d = { sizeof none, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 }; dev_->CreateBuffer(&d, nullptr, &back); D3D11_UNORDERED_ACCESS_VIEW_DESC v{}; v.Format = DXGI_FORMAT_R32_TYPELESS; v.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; v.Buffer = { 0, 4, D3D11_BUFFER_UAV_FLAG_RAW };
        ComPtr<ID3D11UnorderedAccessView> uav; dev_->CreateUnorderedAccessView(to.Get(), &v, &uav); run(sums_.Get(), rgb, w, h, c, c.gain, uav.Get(), 64); ctx_->CopyResource(back.Get(), to.Get()); D3D11_MAPPED_SUBRESOURCE m{}; ctx_->Map(back.Get(), 0, D3D11_MAP_READ, 0, &m);
        std::array<uint32_t, 4> out; std::memcpy(out.data(), m.pData, sizeof out); ctx_->Unmap(back.Get(), 0); return out;
    }
private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    ComPtr<ID3D11Texture2D> texture(int w, int h, DXGI_FORMAT f, D3D11_USAGE use, UINT bind, const void* from)
    {
        const D3D11_TEXTURE2D_DESC d{ UINT(w), UINT(h), 1, 1, f, { 1, 0 }, use, bind, use == D3D11_USAGE_STAGING ? UINT(D3D11_CPU_ACCESS_READ) : 0u, 0 }; const D3D11_SUBRESOURCE_DATA s{ from, UINT(w) * 16, 0 }; ComPtr<ID3D11Texture2D> t; dev_->CreateTexture2D(&d, from ? &s : nullptr, &t); return t;
    }
    void run(ID3D11ComputeShader* cs, const std::vector<float>& rgb, int w, int h, const pm::hdr::SdrCurve& c, float gain, ID3D11UnorderedAccessView* to, int group)
    {
        const struct { uint32_t w, h, pad[2]; pm::hdr::SdrCurve::Numbers n; } k{ uint32_t(w), uint32_t(h), {}, c.For(gain) }; const D3D11_BUFFER_DESC d{ sizeof k, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 }; const D3D11_SUBRESOURCE_DATA s{ &k, 0, 0 };
        ComPtr<ID3D11Buffer> cb; dev_->CreateBuffer(&d, &s, &cb); const auto from = texture(w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, rgb.data()); ComPtr<ID3D11ShaderResourceView> srv; dev_->CreateShaderResourceView(from.Get(), nullptr, &srv);
        ctx_->CSSetShader(cs, nullptr, 0); ctx_->CSSetConstantBuffers(0, 1, cb.GetAddressOf()); ctx_->CSSetShaderResources(0, 1, srv.GetAddressOf()); ctx_->CSSetUnorderedAccessViews(0, 1, &to, nullptr); ctx_->Dispatch(UINT((w + group - 1) / group), UINT((h + group - 1) / group), 1);
        ID3D11UnorderedAccessView* none = nullptr; ctx_->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
    }
    ComPtr<ID3D11Device> dev_; ComPtr<ID3D11DeviceContext> ctx_; ComPtr<ID3D11ComputeShader> curve_, sums_;
};
#endif

// a finished picture as its samples, whatever its layout: from the bytes of a slot
static Pic Unpacked(const uint8_t* at, const OutputLayout& l, int w, int h, int bits, bool one, bool high)
{
    Pic p(w, h, bits); const int bps = bits > 8 ? 2 : 1, shift = high ? 16 - bits : 0; const auto sample = [&](uint64_t off, int pitch, int x, int y) { const uint8_t* s = at + off + size_t(y) * size_t(pitch) + size_t(x * bps); return uint16_t((bps == 1 ? *s : s[0] | s[1] << 8) >> shift); };
    for (int q = 0; q < 3; ++q) for (int y = 0; y < p.PH(q); ++y) for (int x = 0; x < p.PW(q); ++x) p.At(q, x, y) = q == 0 ? sample(0, l.pitchY, x, y) : one ? sample(l.offU, l.pitchC, 2 * x + q - 1, y) : sample(q == 1 ? l.offU : l.offV, l.pitchC, x, y);
    return p;
}
// the film's codes as R'G'B', each chroma sample for its four pixels: by out_yuv.h's numbers, in doubles
static std::vector<float> FilmRgb(const Pic& p, const pm::YuvColour& as)
{
    const pm::ChromaShare s = pm::ChromaShareOf(as.matrix); const pm::YuvCodes n = pm::CodesOf(as.range, p.bits); std::vector<float> rgb(size_t(p.w) * size_t(p.h) * 4);
    for (int y = 0; y < p.h; ++y) for (int x = 0; x < p.w; ++x) { const double l = (p.At(0, x, y) - n.black) / double(n.luma), cb = (p.At(1, x / 2, y / 2) - n.mid) / double(n.chroma), cr = (p.At(2, x / 2, y / 2) - n.mid) / double(n.chroma);
        const double c[4] = { l + s.rv * cr, l + s.gu * cb + s.gv * cr, l + s.bu * cb, 1 }; for (int i = 0; i < 4; ++i) rgb[(size_t(y) * size_t(p.w) + size_t(x)) * 4 + size_t(i)] = float(std::clamp(c[i], 0.0, 1.0)); }
    return rgb;
}
// a film of BT.2020's primaries as the core's colour step hands it to its curve: its light in BT.709's, what lies outside cut
static void To709(std::vector<float>& rgb, double power)
{
    static constexpr double k[3][3] = { { 1.6605, -0.5876, -0.0728 }, { -0.1246, 1.1329, -0.0083 }, { -0.0182, -0.1006, 1.1187 } };
    for (size_t i = 0; i < rgb.size(); i += 4) { double l[3]; for (int q = 0; q < 3; ++q) l[q] = std::pow(double(rgb[i + size_t(q)]), power); for (int q = 0; q < 3; ++q) rgb[i + size_t(q)] = float(std::pow(std::clamp(k[q][0] * l[0] + k[q][1] * l[1] + k[q][2] * l[2], 0.0, 1.0), 1 / power)); }
}
// PQ R'G'B' of BT.2020 in 16 bits as 10-bit 4:2:0, unrounded: a chroma sample is the mean of its pixels
struct Codes { std::vector<double> p[3]; };
static Codes Encoded(const std::vector<uint16_t>& pq, int w, int h)
{
    const pm::LumaShare k = pm::LumaShareOf(pm::YuvColour::kBt2020); const pm::YuvCodes n = pm::CodesOf(pm::YuvColour::kLimited, 10); const int cw = (w + 1) / 2, ch = (h + 1) / 2; Codes o; std::vector<int> of(size_t(cw * ch)); o.p[0].resize(size_t(w * h)); o.p[1].resize(of.size()); o.p[2].resize(of.size());
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const uint16_t* c = &pq[size_t(y * w + x) * 4]; const double r = c[0] / 65535.0, g = c[1] / 65535.0, b = c[2] / 65535.0, l = k.r * r + (1.0 - k.r - k.b) * g + k.b * b; const size_t at = size_t(y / 2 * cw + x / 2);
        o.p[0][size_t(y * w + x)] = n.black + n.luma * l; o.p[1][at] += n.mid + n.chroma * (b - l) / (2 * (1.0 - k.b)); o.p[2][at] += n.mid + n.chroma * (r - l) / (2 * (1.0 - k.r)); ++of[at]; }
    for (int q = 1; q < 3; ++q) for (size_t i = 0; i < of.size(); ++i) o.p[q][i] /= of[i];
    return o;
}

// colours of every kind in soft and hard steps: greys, primaries, skin, dark and bright, so that each part of the curve and each row of its matrix has something to do
static Pic Colours(int w, int h, int bits, const pm::YuvColour& as, double light = 1, int at = 0)
{
    const pm::LumaShare k = pm::LumaShareOf(as.matrix); const pm::YuvCodes n = pm::CodesOf(as.range, bits); Pic p(w, h, bits); const int cw = p.PW(1);
    const auto rgb = [&](int cx, int cy, double (&c)[3]) { const int cell = (cx / 8 + cy / 8 * 9 + at) % 125; for (int i = 0; i < 3; ++i) { static constexpr int kOf[3] = { 1, 5, 25 }; c[i] = light * std::min(1.0, (cell / kOf[i] % 5) / 4.0 + (cx % 8) / 64.0); } };
    const auto code = [&](double v) { return uint16_t(std::clamp(int(v + 0.5), 0, int(n.most))); };
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { double c[3]; rgb(x / 2, y / 2, c); const double l = k.r * c[0] + (1.0 - k.r - k.b) * c[1] + k.b * c[2]; p.At(0, x, y) = code(n.black + n.luma * std::clamp(l + 0.02 * ((x + y) % 3 - 1), 0.0, 1.0));
        const size_t q = size_t(y / 2 * cw + x / 2); p.p[1][q] = code(n.mid + n.chroma * (c[2] - l) / (2 * (1.0 - k.b))); p.p[2][q] = code(n.mid + n.chroma * (c[0] - l) / (2 * (1.0 - k.r))); }
    return p;
}
constexpr float kDim = 110;   // cd/m2: the average of a screen for which the test's bright pictures are too bright, but not by all the extra light
static bool Between(float gain, float whole) { return gain > 0.1f * whole && gain < 0.9f * whole; }   // the limiter is at work: at either end nothing would be told of its sums
static pm::hdr::SdrCurve CurveAt(float times, float average) { pm::hdr::SdrCurve c = pm::hdr::SdrCurveFor(times, 1000, 0, false); c.average = average; c.dither = false; return c; }
static int Apart(const Pic& a, const Pic& b, int q) { int most = a.p[q].size() == b.p[q].size() ? 0 : 1 << 16; for (size_t i = 0; most < 1 << 16 && i < a.p[q].size(); ++i) most = std::max(most, std::abs(int(a.p[q][i]) - int(b.p[q][i]))); return most; }

// each way out in HDR is the same way out without it, put through the processor's form of the curve (logic/hdr/sdr_to_hdr10.h, a code off at most): so the curve is the last step, once, and
// nothing before it is another. In place, on the card and through the host's own commands the bytes are the read ones
enum class Last { Hdr, Seen, Both };   // the last step: the curve, Colour vision assist, or the assist behind the curve
// how far the assisted picture lies from the truth (seen_apart.h), by the same picture without that step; look: with the curve between. greys: how many samples of blocks without colour are another's than without the assist
struct Off { double luma = 0, colour = 0; int greys = 0; };
static Off OffTruth(const Pic& from, const Pic& got, const pm::YuvColour& as, bool wide, const pm::hdr::SdrCurve* look, const pm::vision::Wish& eyes, pm::Light light)
{
    using namespace pm::test; const pm::YuvCodes in = pm::CodesOf(as.range, from.bits), out = pm::CodesOf(look ? int(pm::YuvColour::kLimited) : as.range, got.bits); const pm::ChromaShare s = pm::ChromaShareOf(as.matrix); const pm::LumaShare k = pm::LumaShareOf(pm::YuvColour::kBt2020); Off off;
    const int step = from.w > 600 ? 3 : 1;   // of an enlarged one every third block each way
    for (int cy = 0; cy < from.PH(1); cy += step) for (int cx = 0; cx < from.PW(1); cx += step) {
        Block b{ {}, 0, double(from.At(1, cx, cy)), double(from.At(2, cx, cy)) }; double is[4]; const bool grey = b.u == in.mid && b.v == in.mid;
        for (int y = 2 * cy; y < std::min(from.h, 2 * cy + 2); ++y) for (int x = 2 * cx; x < std::min(from.w, 2 * cx + 2); ++x) { is[b.n] = got.At(0, x, y); b.y[b.n++] = from.At(0, x, y); }
        Block want{ {}, b.n, 0, 0 }; if (!look) want = SeenApart(b, in, as.matrix, eyes, light);
        else { const double cb = (b.u - in.mid) / in.chroma, cr = (b.v - in.mid) / in.chroma;
            for (int i = 0; i < b.n; ++i) { const double l = (b.y[i] - in.black) / in.luma, rgb[3] = { l + s.rv * cr, l + s.gu * cb + s.gv * cr, l + s.bu * cb }; Rgb e; CurveFigures(rgb, *look, wide, e.data()); if (!grey) e = SeenApart(e, eyes, pm::Light::Pq);
                const double Y = k.r * e[0] + (1.0 - k.r - k.b) * e[1] + k.b * e[2]; want.y[i] = out.black + out.luma * Y; want.u += (out.mid + out.chroma * (e[2] - Y) / (2 * (1.0 - k.b))) / b.n; want.v += (out.mid + out.chroma * (e[0] - Y) / (2 * (1.0 - k.r))) / b.n; } }
        for (int i = 0; i < b.n; ++i) { off.luma = std::max(off.luma, std::fabs(is[i] - want.y[i])); off.greys += !look && grey && is[i] != b.y[i]; }
        off.colour = std::max({ off.colour, std::fabs(got.At(1, cx, cy) - want.u), std::fabs(got.At(2, cx, cy) - want.v) }); off.greys += !look && grey && (got.At(1, cx, cy) != b.u || got.At(2, cx, cy) != b.v);
    }
    return off;
}
// Where the processor draws (a hosted machine: some 13 s an engine, and it is the engines that cost), the assist takes each way once, every other one on the card, with HDR those of 10 bits; and of the made pictures one: its step is the same shader behind each
static void TestLastWays(logic_test::Counts& lt_counts_, int bits, bool card, Last last)   // of a film of that depth; card: its pictures stay on the card, else they are read
{
    constexpr int kModes = 5; const bool some = last != Last::Hdr && Device()->Info().cpu; const int modes = some ? 2 : kModes; struct Way { int w, h, bits; bool one; Upscaler up; bool grain, boxes; pm::YuvColour as; bool wide = false; };
    std::vector<Way> ways; for (const bool one : { false, true }) { const pm::YuvColour as{ bits == 8 ? 1 : 6, one ? 2 : 1 };
        ways.push_back({ 448, 256, bits, one, Upscaler::None, false, false, as }); ways.push_back({ 448, 256, bits, one, one ? Upscaler::Nis : Upscaler::Fsr, true, true, as }); ways.push_back({ 333, 199, bits, one, Upscaler::None, true, false, as }); const int rest = 1 + (bits == 10) * 2 + one; ways.push_back({ 320 + rest, 196 + rest, bits, one, Upscaler::None, false, false, as }); }
    if (bits == 10) ways.push_back({ 448, 256, 10, false, Upscaler::None, false, false, { 9, 1 }, true });
    int kinds = 0; const bool curve = last != Last::Seen;
    for (const Way& way : ways) {
        const int at = int(&way - ways.data()); const pm::vision::Wish eyes{ pm::vision::Kind(1 + kinds++ % 3), way.grain ? 60u : 100u }; if (some && ((at + at / 4) % 2 == 1) != card) continue; const pm::Light light = way.wide ? pm::Light::Pq : pm::Light::Sdr;   // a film of BT.2020's primaries without the curve: HDR10
        Config c; c.width = way.w; c.height = way.h; c.bits = way.bits; c.upscaler = way.up; c.byAuto = false; if (way.up != Upscaler::None) { c.outWidth = 2 * way.w; c.outHeight = 2 * way.h; }
        c.grain.back = way.grain; c.grain.allowCpu = true; if (way.boxes) c.areas = { pm::areas::Read(areas_golden::kLists[0]).value_or(pm::areas::List{}) }; c.deviceReadback = card;
        const pm::hdr::SdrCurve look = CurveAt(5, 0); Pic out[2][kModes]; std::string err; bool ok = true, same = true, first = true; OutputLayout l;
        for (const bool hdr : { false, true }) {
            if (hdr) { if (curve) c.hdr.emplace(look, way.as, way.wide); if (last != Last::Hdr) c.seen.emplace(eyes, way.as, light); c.semiPlanarOut = way.one; c.msbOut = way.one && (curve || way.bits > 8); } Engine e; ok = ok && MakeEngine(e, c, err); if (!ok) break; int s[2] = {}; PairStats st; pm::grain::Back lost; for (double& a : lost.amount) a = 3; lost.w = uint32_t(way.w); lost.h = uint32_t(way.h);
            for (int i = 0; ok && i < 2; ++i) { Pic p = Colours(way.w, way.h, way.bits, way.as, 1, i); YuvView v = p.View(); v.at = 400000 * i; ok = (s[i] = e.Upload(v, err)) >= 0; if (ok) e.GivesBack(v.at, lost); }
            const int pair = ok ? e.Estimate(s[0], s[1], -1, st, err) : -1; ok = pair >= 0; if (!ok) break; l = e.Layout(); const int ow = e.OutWidth(), oh = e.OutHeight(), bits = e.OutBits(); const bool one = hdr && way.one; first = first && bits == (hdr && curve ? 10 : way.bits) && e.Changes(s[1]) == (hdr || way.grain || way.up != Upscaler::None);
            if (hdr) first = first && l.pitchY % 8 == 0 && l.pitchC % 8 == 0;
            Buffer host; ok = Device()->CreateBuffer(l.stride, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, host, err);
            for (int m = 0; ok && m < modes; ++m) for (int again = 0; ok && again < 2; ++again) {   // m 0: the film's own picture; twice, as a held one is
                int n = -1; uint64_t tk = 0; ok = (m ? e.Generate(pair, 0.5f, m - 1, n, tk, err) : e.Real(s[1], n, tk, err)) && e.Wait(tk, err); if (!ok) break; Pic p;
                if (card) { ok = e.Export(n, [&](VkCommandBuffer cb, const OutSource& from, std::string&) { first = first && from.bits == bits; const VkBufferCopy all{ from.offset, 0, l.stride }; vkCmdCopyBuffer(cb, from.buffer, host.buf, 1, &all); return true; }, {}, tk, err) && e.Wait(tk, err); if (ok) p = Unpacked(static_cast<const uint8_t*>(host.map), l, ow, oh, bits, one, one && bits > 8); }
                else { std::vector<uint8_t> raw(size_t(l.stride)); YuvOut to; to.data[0] = raw.data(); to.data[1] = raw.data() + l.offU; to.data[2] = one ? nullptr : raw.data() + l.offV; to.stride[0] = l.pitchY; to.stride[1] = to.stride[2] = l.pitchC; e.Read(n, to); p = Unpacked(raw.data(), l, ow, oh, bits, one, one && bits > 8); }
                if (again) for (int q = 0; q < 3; ++q) same = same && p.p[q] == out[hdr][m].p[q]; else out[hdr][m] = std::move(p);
            }
            if (const uint64_t align = card || !hdr ? 0 : e.HostImportAlignment(); ok && align) {
                const uint64_t size = (l.stride + align - 1) / align * align; std::vector<uint8_t> raw(size_t(size + align)); uint8_t* const p = raw.data() + (align - uintptr_t(raw.data()) % align) % align; std::string no; const int id = e.ImportHostOutput(p, size, no); uint64_t tk = 0;
                for (int m = 0; id >= 0 && ok && m < 2; ++m) { ok = (m ? e.GenerateInto(pair, 0.5f, 0, id, tk, err) : e.RealInto(s[1], id, tk, err)) && e.Wait(tk, err); const Pic got = Unpacked(p, l, ow, oh, bits, one, one && bits > 8); for (int q = 0; q < 3; ++q) same = same && got.p[q] == out[1][m].p[q]; } if (id >= 0) e.ReleaseOutput(id); }
            if (ok && hdr && card) { int n = -1; uint64_t tk = 0; const auto rec = [&](VkCommandBuffer cb, const Engine::PackedDesc& d, std::string&) { first = first && d.bps == (bits > 8 ? 2 : 1) && d.pitchY == l.pitchY && d.offU == l.offU; const VkBufferCopy all{ d.offset, 0, l.stride }; vkCmdCopyBuffer(cb, d.buffer, host.buf, 1, &all); return true; };
                for (int m = 0; ok && m < 2; ++m) { ok = (m ? e.GenerateWith(pair, 0.5f, 0, rec, n, tk, err) : e.RealWith(s[1], rec, n, tk, err)) && e.Wait(tk, err); if (ok) { e.ReleaseOut(n); const Pic got = Unpacked(static_cast<const uint8_t*>(host.map), l, ow, oh, bits, one, one && bits > 8); for (int q = 0; q < 3; ++q) same = same && got.p[q] == out[1][m].p[q]; } } }
            Device()->Destroy(host);
        }
        int luma = 0, colour = 0; const pm::hdr::SdrToHdr10 made(look, way.as, way.wide, way.bits, 4);
        for (int m = 0; ok && last == Last::Hdr && m < kModes; ++m) { Pic& from = out[0][m]; Pic want(from.w, from.h, 10); const YuvView v = from.View(); const YuvOut to = want.Out(); const ptrdiff_t ss[3] = { v.stride[0], v.stride[1], v.stride[2] }, ds[3] = { to.stride[0], to.stride[1], to.stride[2] }; const uint8_t* const src[3] = { v.data[0], v.data[1], v.data[2] }; uint8_t* const dst[3] = { to.data[0], to.data[1], to.data[2] };
            made(src, ss, from.w, from.h, dst, ds); want.FromBytes(); luma = std::max(luma, Apart(want, out[1][m], 0)); colour = std::max({ colour, Apart(want, out[1][m], 1), Apart(want, out[1][m], 2) }); }
        const std::string name = pm::Printed("%s %dx%d %d bit, %s, %s%s%s%s", last == Last::Hdr ? "HDR" : curve ? "HDR and the assist" : "the assist", way.w, way.h, way.bits, way.one ? "interleaved" : "planar", UpscalerName(way.up), way.grain ? ", grain" : "", way.boxes ? ", boxes" : way.wide ? ", BT.2020" : "", card ? ", on the card" : "");
        if (last != Last::Hdr) {
            Off off; for (int m = 0; ok && m < modes; ++m) { const Off is = OffTruth(out[0][m], out[1][m], way.as, way.wide, curve ? &look : nullptr, eyes, light); off.luma = std::max(off.luma, is.luma); off.colour = std::max(off.colour, is.colour); off.greys += is.greys; }
            constexpr double most = 1; std::printf("  %s, kind %u: %.2f codes of luma, %.2f of colour off the truth\n", name.c_str(), uint32_t(eyes.kind), off.luma, off.colour);
            CHECK_MSG(ok && off.luma < most && off.colour < most && !off.greys && Apart(out[0][0], out[1][0], 1) > 5, "%s, kind %u: %.2f codes of luma, %.2f of colour off the truth, %d grey samples moved; %s", name.c_str(), uint32_t(eyes.kind), off.luma, off.colour, off.greys, err.c_str());
        }
        CHECK_MSG(ok && luma <= 1 && colour <= 1, "%s: %d codes of luma, %d of colour from the ordinary picture put through the curve; %s", name.c_str(), luma, colour, err.c_str());
        CHECK_MSG(first && same, "%s: %s", name.c_str(), !first ? "its facts (depth, rows, whether it changes the film's own) are wrong" : "a held picture, one written in place or one handed on is another");
    }
}

// Colour vision assist on this card over the hardest colours there are (tests/support/seen_hard.h): within a code of the truth, and no grey among them
static void TestHard(logic_test::Counts& lt_counts_, int bits)
{
    const struct { int matrix; pm::Light light; } rows[] = { { 6, pm::Light::Pq }, { 9, pm::Light::Pq }, { 9, pm::Light::Hlg }, { 1, pm::Light::Sdr } };
    const bool card = !Device()->Info().cpu;
    for (const auto& r : rows) for (const uint32_t kind : { 1u, 2u, 3u }) for (const uint32_t percent : { 50u, 100u }) {
        if (!card && (percent == 50) != ((kind + uint32_t(&r - rows)) % 2 == 0)) continue;   // where the processor draws: each kind in each film at one strength, each strength with each kind
        constexpr int kRow = 512, kStep = 4; pm::vision::Film f; f.wish = { pm::vision::Kind(kind), percent }; f.codes = { r.matrix, pm::YuvColour::kLimited }; f.light = r.light;
        const auto hard = pm::test::HardColours(f, bits, (bits > 8 ? kStep : 1) * (card ? 1 : 4)); const int lines = (int(hard.size()) + kRow - 1) / kRow;
        Config c; c.width = 2 * kRow; c.height = 2 * lines; c.bits = bits; c.hudLock = 0; c.seen.emplace(f.wish, f.codes, f.light); Pic p(c.width, c.height, bits), got(c.width, c.height, bits);
        for (int i = 0; i < kRow * lines; ++i) { const auto& h = hard[size_t(i) % hard.size()]; const int x = i % kRow, y = i / kRow; for (int k = 0; k < 4; ++k) p.At(0, 2 * x + (k & 1), 2 * y + (k >> 1)) = uint16_t(h[0]); p.p[1][size_t(i)] = uint16_t(h[1]); p.p[2][size_t(i)] = uint16_t(h[2]); }
        Engine e; std::string err; int n = -1; uint64_t tk = 0; const int s = MakeEngine(e, c, err) ? e.Upload(p.View(), err) : -1; const YuvOut to = got.Out(); const bool ok = s >= 0 && e.Cfg().seen && e.Real(s, n, tk, err) && e.Wait(tk, err); if (ok) e.Read(n, to); got.FromBytes();
        const pm::test::SeenOff is = pm::test::Against(c.width, c.height, bits, f, [&](int q, int x, int y) { return int(p.At(q, x, y)); }, [&](int q, int x, int y) { return int(got.At(q, x, y)); });
        std::printf("  the hardest colours, %d bit, matrix %d, light %u, kind %u, %u %%: %zu of them, %.2f codes off at most\n", bits, r.matrix, uint32_t(r.light), kind, percent, hard.size(), is.off);
        CHECK_MSG(ok && hard.size() > 5000 && is.Right(), "the hardest colours, %d bit, matrix %d, light %u, kind %u, %u %%: %.2f codes off, moved %.0f of %.0f; %s", bits, r.matrix, uint32_t(r.light), kind, percent, is.off, is.moved, is.asked, err.c_str());
    }
}

#ifdef _WIN32
// the formula, by the core's own stage: on R'G'B' made of the film's codes, encoded in doubles, every sample within a rounding; and the limiter's sums of the same picture, by the gain they give
static void TestHdrCore(logic_test::Counts& lt_counts_, int bits)
{
    std::string why; CoreStage core(why); CHECK_MSG(core.ok(), "%s", why.c_str()); if (!core.ok()) return; constexpr int kW = 400, kH = 240; double worst[2] = {};
    for (const pm::YuvColour as : { pm::YuvColour{ 1, 1 }, pm::YuvColour{ 6, 1 }, pm::YuvColour{ 9, 1 }, pm::YuvColour{ 1, 2 } }) for (const float times : { 1.0f, 2.0f, 5.0f }) {
        Pic p = Colours(kW, kH, bits, as), got(kW, kH, 10); const pm::hdr::SdrCurve look = CurveAt(times, 0); Config c; c.width = kW; c.height = kH; c.bits = bits; const bool wide = as.matrix == 9; c.hdr.emplace(look, as, wide); c.hudLock = 0;
        Engine e; std::string err; int n = -1; uint64_t tk = 0; const int s = MakeEngine(e, c, err) ? e.Upload(p.View(), err) : -1; const YuvOut to = got.Out(); const bool ok = s >= 0 && e.Real(s, n, tk, err) && e.Wait(tk, err); if (ok) e.Read(n, to); got.FromBytes();
        std::vector<float> rgb = FilmRgb(p, as); if (wide) To709(rgb, look.gamma); const Codes want = Encoded(core.curve(rgb, kW, kH, look, look.gain), kW, kH); double most[2] = {};
        for (int q = 0; q < 3; ++q) for (size_t i = 0; i < want.p[q].size(); ++i) most[q > 0] = std::max(most[q > 0], std::abs(double(got.p[q][i]) - want.p[q][i]));
        for (int q = 0; q < 2; ++q) worst[q] = std::max(worst[q], most[q]);
        CHECK_MSG(ok && most[0] < 0.6 && most[1] < 0.6, "the core's curve, %d bit, matrix %d, range %d, boost %.0f: %.2f codes of luma, %.2f of colour from it (0.5 is the rounding); %s", bits, as.matrix, as.range, times, most[0], most[1], err.c_str());
        if (times < 2) continue;
        pm::hdr::SdrCurve held = look; held.average = kDim; c.hdr->curve = held; Engine l; float first = -1, then = -1; bool made = MakeEngine(l, c, err);   // a dim screen: the picture is too bright for it as a whole
        for (int i = 0; made && i < 2; ++i) { YuvView v = p.View(); v.at = 400000 * i; const int at = l.Upload(v, err); made = at >= 0 && l.Real(at, n, tk, err); const float now = l.CurveGain(); (i ? then : first) = now; made = made && l.Wait(tk, err); if (made) l.Read(n, to); l.ReleaseSlot(at); }
        pm::hdr::CurveLimiter rule; rule.Take(core.sums(rgb, kW, kH, held).data(), 0, 0, held);   // a picture has the light its own sums give, the first one too
        CHECK_MSG(made && std::abs(first - rule.Gain(held)) < 0.003f && std::abs(then - first) < 0.003f && Between(then, held.gain), "the limiter, %d bit, matrix %d, boost %.0f: %.4f, then %.4f; by the core's sums %.4f; %s", bits, as.matrix, times, first, then, rule.Gain(held), err.c_str());
    }
    std::printf("  HDR against the core's own stage: %.3f codes of luma at most, %.3f of colour (0.5 is the rounding)\n", worst[0], worst[1]);
}
#endif

// the limiter over a film goes by its pictures and never by the clock: each film picture has the light its own sums give, a cut's first one and the first behind a seek too; the made ones behind it have
// the same; shown again it is the same picture. queued: so many finished pictures wait for the card while the next are asked for, as in a pipeline; pairs: added pictures are made
struct LimiterFilm { const Config& c; std::vector<Pic> film; int seekAt = -1; bool madeAlone = false; };   // seekAt: this picture comes behind a seek back to the beginning; madeAlone: a host that shows by the clock shows none of the film's own
static std::vector<float> Lights(const LimiterFilm& f, int queued, bool pairs, std::string& err)
{
    Engine e; std::vector<float> gain; if (!MakeEngine(e, f.c, err)) return gain; std::vector<int> slots; std::deque<std::pair<int, uint64_t>> out; bool ok = true; int pair = -1; const int all = int(f.film.size());
    const auto finish = [&](size_t left) { while (ok && out.size() > left) { ok = e.Wait(out.front().second, err); e.ReleaseOut(out.front().first); out.pop_front(); } };
    const auto show = [&](int slot, int mode) { finish(size_t(queued)); int n = -1; uint64_t tk = 0; ok = ok && (mode < 0 ? e.Real(slot, n, tk, err) : e.Generate(pair, 0.5f, mode, n, tk, err)); if (ok) out.push_back({ n, tk }); };
    int came = 0; const auto come = [&] { if (came == f.seekAt) e.Restart(); Pic p = f.film[size_t(came)]; YuvView v = p.View(); v.at = 417083ll * (came >= f.seekAt && f.seekAt >= 0 ? came - f.seekAt : came); ++came; const int s = e.Upload(v, err); ok = ok && s >= 0; slots.push_back(s); };
    for (int i = 0; ok && i < all; ++i) {
        while (ok && came < std::min(all, f.seekAt > i ? std::min(f.seekAt, i + 1 + queued) : i + 1 + queued)) come();   // read ahead, but not over a seek
        if (pairs && i) { PairStats st; if (pair >= 0) e.ReleasePair(pair); pair = i == f.seekAt ? -1 : e.Estimate(slots[size_t(i - 1)], slots[size_t(i)], -1, st, err); ok = ok && (pair >= 0 || i == f.seekAt); }
        if (f.madeAlone) { if (pair >= 0) { show(-1, 0); gain.push_back(e.CurveGain()); } if (i > 1) { finish(0); e.ReleaseSlot(slots[size_t(i - 2)]); } continue; }   // of the picture before
        show(slots[size_t(i)], -1); const float now = e.CurveGain(); gain.push_back(now); if (pairs && pair >= 0) { show(-1, 0); ok = ok && e.CurveGain() == now; } show(slots[size_t(i)], -1); ok = ok && e.CurveGain() == now;
        if (i > 1) { finish(0); e.ReleaseSlot(slots[size_t(i - 2)]); }
    }
    finish(0); if (!ok && err.empty()) err = "a made or a repeated picture moved the light"; if (!ok) gain.clear(); return gain;
}
static void TestHdrLimiter(logic_test::Counts& lt_counts_)
{
    constexpr int kW = 320, kH = 192, kAt = 5, kAll = 10; const pm::YuvColour as; std::string err; Config c; c.width = kW; c.height = kH; c.hudLock = 0; c.outSlots = 6; pm::hdr::SdrCurve look = CurveAt(5, kDim); c.hdr.emplace(look, as, false); const float whole = look.gain;
    const auto say = [&](const char* what, const std::vector<float>& g) { std::printf("  HDR limiter, %s:", what); for (const float x : g) std::printf(" %.3f", x); std::printf("\n"); };
    std::vector<Pic> bright, even; for (int i = 0; i < kAll; ++i) { bright.push_back(Colours(kW, kH, 8, as, i < kAt ? 0.35 : 1, i < kAt ? 0 : 60)); even.push_back(Make(kW, kH, 8, 2.0 * i, 0, i >= kAt)); }   // even: a cut between two scenes of one brightness
    // a dark scene, then a bright one: at its first picture, whether pictures are made or not, whether the host waits for each or not
    const auto first = Lights({ c, bright }, 0, true, err); say("a bright cut", first); CHECK_MSG(first.size() == kAll && first[kAt - 1] > 0.9f * whole && Between(first[kAt], whole) && std::abs(first[kAt] - first[kAll - 1]) < 0.02f * whole, "a bright cut: %zu pictures; %s", first.size(), err.c_str());
    for (const bool pairs : { false, true }) for (const int queued : { 0, 3 }) { const auto g = Lights({ c, bright }, queued, pairs, err); CHECK_MSG(g == first, "%d pictures queued, %s: another light than the film has; %s", queued, pairs ? "x2" : "x1", err.c_str()); }
    { const auto alone = Lights({ c, bright, -1, true }, 0, true, err); bool same = alone.size() + 1 == first.size(); for (size_t i = 0; same && i < alone.size(); ++i) same = alone[i] == first[i]; CHECK_MSG(same, "made pictures alone are shown, %zu of them: another light than the film has; %s", alone.size(), err.c_str()); }
    look.average = 95; c.hdr->curve = look;
    const auto cut = Lights({ c, even }, 3, true, err), slides = Lights({ c, even }, 3, false, err), sought = Lights({ c, even, kAt }, 3, false, err); say("a cut of one brightness", cut); say("the same without pairs", slides); say("a seek there", sought);
    const auto atOnce = [&](const std::vector<float>& g) { return g.size() == kAll && g[kAt - 1] > 0.9f * whole && Between(g[kAt], whole) && std::abs(g[kAt] - g[kAll - 1]) < 0.05f * whole; };
    CHECK_MSG(atOnce(cut), "a cut between scenes of one brightness: %s", err.c_str()); CHECK_MSG(atOnce(sought), "a seek between them: %s", err.c_str());
    bool down = slides.size() == kAll; for (int i = kAt; down && i < kAll; ++i) down = slides[size_t(i)] < slides[size_t(i - 1)]; CHECK_MSG(down && slides[kAt] > cut[kAt], "without pairs nobody tells of that cut, as on the core: the light goes there step by step; %s", err.c_str());
    {   // what that costs at x1, in Kodi's order of calls: a picture comes, goes out at once and is waited for; beside the same without a limiter (printed; the PC is shared, so no bound but a refresh at 60 Hz)
        double ms[2] = {}; for (const bool limits : { false, true }) { Config d = c; d.width = 1920; d.height = 1080; d.hdr->curve.average = limits ? kDim : 0; Engine e; Pic p = Make(1920, 1080, 8, 0, 0); const YuvView v = p.View(); std::vector<double> took; bool ok = MakeEngine(e, d, err);
            for (int i = 0; ok && i < 40; ++i) { int n = -1; uint64_t tk = 0; const double from = pm::MonoMs(); const int s = e.Upload(v, err); ok = s >= 0 && e.Real(s, n, tk, err) && e.Wait(tk, err); took.push_back(pm::MonoMs() - from); e.ReleaseOut(n); e.ReleaseSlot(s); }
            std::nth_element(took.begin(), took.begin() + 20, took.end()); ms[limits] = ok ? took[20] : 1e9; }
        const bool processor = Device()->Info().cpu; std::printf("  HDR at x1, 1080 lines, a picture in and out: %.2f ms with the limiter, %.2f without\n", ms[1], ms[0]); CHECK_MSG(ms[1] < 1e9 && (processor || ms[1] - ms[0] < 1000.0 / 60), "x1: %.2f ms with the limiter, %.2f without; %s", ms[1], ms[0], err.c_str());
    }
    {   // a card whose buffers are too small for it: the film without HDR, said once, before no film
        auto& limits = const_cast<VkPhysicalDeviceLimits&>(Device()->Limits()); const uint32_t was = std::exchange(limits.maxStorageBufferRange, 65536); Engine e; const bool open = MakeEngine(e, c, err); limits.maxStorageBufferRange = was; Pic p = Colours(kW, kH, 8, as), o(kW, kH, 8); const YuvOut to = o.Out(); int n = -1; uint64_t tk = 0;
        const int s = open ? e.Upload(p.View(), err) : -1; const bool ok = s >= 0 && e.Real(s, n, tk, err) && e.Wait(tk, err); if (ok) e.Read(n, to); o.FromBytes();
        CHECK_MSG(ok && !e.Cfg().hdr && e.OutBits() == 8 && o.p[0] == p.p[0] && o.p[1] == p.p[1] && e.Light().lack.why == "failed" && e.Light().words.find("could not be set up") != std::string::npos, "a card that cannot: \"%s\"; %s", e.Light().words.c_str(), err.c_str());
    }
    Pic got[2]; bool ok = true; for (const bool dither : { false, true }) { Config d = c; d.hdr->curve.average = 0; d.hdr->curve.dither = dither; Engine g; Pic p = Colours(kW, kH, 8, as); int n = -1; uint64_t tk = 0; const int s = MakeEngine(g, d, err) ? g.Upload(p.View(), err) : -1; got[dither] = Pic(kW, kH, 10); const YuvOut to = got[dither].Out(); ok = ok && s >= 0 && g.Real(s, n, tk, err) && g.Wait(tk, err); if (ok) g.Read(n, to); got[dither].FromBytes(); }
    double shift = 0; size_t moved = 0; for (size_t i = 0; i < got[0].p[0].size(); ++i) { const int d = int(got[1].p[0][i]) - int(got[0].p[0][i]); shift += d; moved += d != 0; } shift /= double(got[0].p[0].size());
    CHECK_MSG(ok && Apart(got[0], got[1], 0) == 1 && Apart(got[0], got[1], 1) == 1 && std::abs(shift) < 0.02 && moved > got[0].p[0].size() / 10, "dither: %d codes at most, %.3f on average, %zu samples moved; %s", Apart(got[0], got[1], 0), shift, moved, err.c_str());
}

// The way through normal memory, 2160 lines in 10 bit: the film's own picture, a made one and one with an area left alone (the whole picture), interleaved (Kodi's frame buffer), and the film's in HDR, each beside the same one
// in planes without HDR, on this card and this PC as busy as it is now. Stores that cross the bus one by one take the film's own nine to fifty times as long (seen here); a made one hardly longer, so its time is printed and decides nothing
static void TestBus(logic_test::Counts& lt_counts_)
{
    if (Device()->Info().cpu) { std::printf("  NOT RUN: the ways through normal memory beside one another (a software device has no bus)\n"); return; }
    enum Kind { Film, Made, Boxes }; static constexpr const char* kSay[] = { "a film picture", "a made picture", "a made picture with an area left alone" }; std::string err;
    constexpr double kHdrRoom = 8, kRoom = 4;   // HDR is a step more. The film's own one interleaved took 9 to 18 times the one in planes with such stores, and pairs of words at once take about as long (pack.comp: 1.2 times)
    const auto takes = [&](Kind kind, bool pairs, bool hdr) {
        constexpr int kTimes = 15, kW = 3840, kH = 2160; Config c; c.width = kW; c.height = kH; c.bits = 10; c.hudLock = 0; c.semiPlanarOut = c.msbOut = pairs; if (hdr) c.hdr.emplace(pm::hdr::SdrCurve{}, pm::YuvColour{}, false);
        if (kind == Boxes) { pm::areas::List all{}; all[0] = { 0, 0, pm::areas::kWhole, pm::areas::kWhole }; c.areas = { all }; }
        Engine e; int s[2] = { -1, -1 }, pair = -1; PairStats st; bool ok = MakeEngine(e, c, err); for (int i = 0; ok && i < (kind == Film ? 1 : 2); ++i) { Pic p = Make(kW, kH, 10, 2.0 * i, 0); ok = (s[i] = e.Upload(p.View(), err)) >= 0; }
        if (ok && kind != Film) ok = (pair = e.Estimate(s[0], s[1], -1, st, err)) >= 0;
        std::vector<double> ms; for (int i = 0; ok && i < kTimes; ++i) { int n = -1; uint64_t tk = 0; const double from = pm::MonoMs(); ok = (kind == Film ? e.Real(s[0], n, tk, err) : e.Generate(pair, 0.5f, 0, n, tk, err)) && e.Wait(tk, err); ms.push_back(pm::MonoMs() - from); if (ok) e.ReleaseOut(n); }
        std::sort(ms.begin(), ms.end()); return ok ? ms[kTimes / 2] : 0.0; };
    const struct { Kind kind; bool pairs, hdr; } rows[] = { { Film, true, false }, { Made, true, false }, { Boxes, true, false }, { Film, false, true }, { Film, true, true } };
    double inPlanes[3]; for (const Kind k : { Film, Made, Boxes }) inPlanes[k] = takes(k, false, false);
    for (const auto& r : rows) {
        const double ms = takes(r.kind, r.pairs, r.hdr), beside = inPlanes[r.kind]; const std::string name = std::string(kSay[r.kind]) + (r.pairs ? ", interleaved" : ", in planes") + (r.hdr ? ", in HDR" : "");
        std::printf("  through normal memory, %s: %.2f ms; in planes without HDR %.2f\n", name.c_str(), ms, beside); CHECK_MSG(beside > 0 && ms > 0 && (r.kind != Film || ms < (r.hdr ? kHdrRoom : kRoom) * beside), "through normal memory, %s: %.2f ms, %.2f in planes without HDR; %s", name.c_str(), ms, beside, err.c_str());
    }
}

// Colour vision assist in the engine that opens, where the film's own pictures keep up with it: what is added and what Auto chose goes before it. Where even they do not, it stays all the same, the user's own, with words for the
// log and for the app; only a card that makes no such picture goes without. A pair and a made picture take 5 ms here, 24 a second
static void TestSeenFilm(logic_test::Counts& lt_counts_)
{
    Config plain; plain.width = 1120; plain.height = 704; plain.hudLock = 0; Engine alone, e; std::string err; CHECK(MakeEngine(alone, plain, err)); const DeviceInfo& on = alone.Device(); const ShowSeen eyes({ pm::vision::Kind::Green, 100 }, {}, pm::Light::Sdr);
    pm::PortableFacts f; f.fps = 24; f.displayHz = 48; f.height = 704; f.vrr = 1; f.gpu = true; f.showMs = 0; const pm::PortableAsk film{ f, "", pm::kRouteKodiPortable };
    const struct { double ms; bool film, refused, runs; int k; const char *words, *why; } rows[] = { { 5, true, false, true, 2, "", "" }, { 20, true, false, true, 1, "", "" }, { 40, true, false, true, 1, "Colour vision assist stays as you switched it on, expect dropped frames: this card needs about 40.0 ms for each picture of ", "stays" },
        { 40, false, false, true, 0, "", "" }, { 0, true, true, false, 2, "Colour vision assist left out: this card made no assisted picture", "other" } };
    for (const auto& r : rows) {
        Config c = plain; c.height -= 16 * int(1 + &r - rows); Costs().Give(KeyOf(on, c), { 5, 5, true }); c.seen = eyes; if (r.film) c.film = film;
        if (r.ms > 0) CurveCosts().Give(CurveKeyOf(on, c), { r.ms }); if (r.refused) CurveCosts().Refuse(CurveKeyOf(on, c), "it made no picture");
        const bool open = MakeEngine(e, c, err); const Lighting& is = e.Seen(); const pm::PortablePlan plan = r.film && open ? pm::DecidePortable(AskOf(e)) : pm::PortablePlan{};
        CHECK_MSG(open && e.Cfg().seen.has_value() == r.runs && is.words.rfind(r.words, 0) == 0 && is.words.empty() == !*r.words && is.lack.why == r.why && (is.words.empty() || is.lack.row == "ColourVision") && (!r.film || (plan.k == r.k && plan.each.vision.on == r.runs)),
                  "the assist takes %.0f ms: %s, x%d, \"%s\", %s; %s; %s", r.ms, e.Cfg().seen ? "runs" : "left out", plan.k, is.words.c_str(), is.lack.why.c_str(), plan.why.c_str(), err.c_str());
    }
    {   // Auto's HDR and the assist, room for one of them: the assist stays. Both by hand: both stay, and both say so
        for (const bool byAuto : { true, false }) { Config c = plain; c.height = byAuto ? 560 : 544; Costs().Give(KeyOf(on, c), { 5, 5, true }); c.film = film; c.hdr.emplace(CurveAt(5, 0), pm::YuvColour{}, false); c.hdrMayGo = byAuto; Config both = c, seen = c; both.seen = eyes; seen.seen = eyes; seen.hdr.reset();
            CurveCosts().Give(CurveKeyOf(on, c), { 20 }); CurveCosts().Give(CurveKeyOf(on, both), { 40 }); CurveCosts().Give(CurveKeyOf(on, seen), { 20 }); const bool open = MakeEngine(e, both, err);
            CHECK_MSG(open && e.Cfg().seen && e.Cfg().hdr.has_value() != byAuto && !e.Light().words.empty() && e.Seen().words.empty() == byAuto, "HDR %s and the assist, room for one: %s, %s; \"%s\" \"%s\" %s", byAuto ? "by Auto" : "by hand", e.Cfg().hdr ? "HDR" : "no HDR", e.Cfg().seen ? "assisted" : "not assisted", e.Light().words.c_str(), e.Seen().words.c_str(), err.c_str()); }
    }
    // a film without added pictures leaves what the assist took, under a key of its own and none other; the engine says that it changes the film's own pictures
    Pic a = Make(304, 156, 8, 0, 0), o(304, 156, 8); const YuvView v = a.View(); const YuvOut to = o.Out(); Config c; c.width = 304; c.height = 156; c.seen = eyes;
    const auto known = [&] { return CurveCosts().Have(CurveKeyOf(on, c)).value_or(CurveCost{}).ms; }; const double before = known(); const bool played = PlayAtOne(e, c, v, to, err);
    CHECK_MSG(played && before == 0 && known() == 0 && MakeEngine(e, c, err) && known() > 0 && known() < 500 && !Costs().Have(KeyOf(on, c)) && !Costs().Have(KeyOf(on, Plain(c))), "an assisted film at x1: %.3f ms %s", known(), err.c_str());
}

// Auto's HDR where the film's own pictures keep up with it (which that is: tests/contract/live_cost.cpp), in the engine that opens: left out, that one is one without HDR, with words for the log and for
// the app. By hand it stays, and so it does where nobody says which film. A pair and a made picture take 5 ms here, 24 a second
static void TestHdrFilm(logic_test::Counts& lt_counts_)
{
    Config plain; plain.width = 1280; plain.height = 720; plain.hudLock = 0; Engine alone, e; std::string err; CHECK(MakeEngine(alone, plain, err)); const DeviceInfo& on = alone.Device();
    pm::PortableFacts f; f.fps = 24; f.displayHz = 48; f.height = 720; f.vrr = 1; f.gpu = true; f.showMs = 0; const pm::PortableAsk film{ f, "", pm::kRouteKodiPortable };
    const struct { double ms; bool byAuto, film, refused, runs; const char *words, *why; } rows[] = { { 5, true, true, false, true, "", "" }, { 20, true, true, false, true, "", "" }, { 40, true, true, false, false, "SDR to HDR left out: this card needs about 40.0 ms for each picture of ", "slow" },
        { 40, false, true, false, true, "SDR to HDR stays as you set it, expect dropped frames: this card needs about 40.0 ms for each picture of ", "" }, { 40, true, false, false, true, "", "" }, { 0, true, true, true, false, "SDR to HDR left out: this card made no HDR picture", "other" } };
    int h = 720;
    for (const auto& r : rows) {
        Config c = plain; c.height = h -= 16; Costs().Give(KeyOf(on, c), { 5, 5, true }); c.hdr.emplace(CurveAt(5, 0), pm::YuvColour{}, false); c.hdrMayGo = r.byAuto; if (r.film) c.film = film;   // a size of its own: keys of its own
        if (r.ms > 0) CurveCosts().Give(CurveKeyOf(on, c), { r.ms }); if (r.refused) CurveCosts().Refuse(CurveKeyOf(on, c), "it made no picture");
        const bool open = MakeEngine(e, c, err); const Lighting& is = e.Light();
        CHECK_MSG(open && e.Cfg().hdr.has_value() == r.runs && e.OutBits() == (r.runs ? 10 : 8) && is.words.rfind(r.words, 0) == 0 && is.words.empty() == !*r.words && is.lack.why == r.why && (is.lack.why != "slow" || (is.lack.takes == r.ms && std::abs(is.lack.left - 35.4) < 0.05)),
                  "HDR that takes %.0f ms, %s: %s, \"%s\", %s %.1f %.1f; %s", r.ms, r.byAuto ? "Auto" : "by hand", e.Cfg().hdr ? "runs" : "left out", is.words.c_str(), is.lack.why.c_str(), is.lack.takes, is.lack.left, err.c_str());
        if (open && r.film && r.runs) { const pm::PortableAsk ask = AskOf(e); const pm::PortablePlan plan = pm::DecidePortable(ask); CHECK_MSG(ask.facts.each.hdr.ms == r.ms && !ask.facts.each.hdr.mayGo && ask.facts.pairMs == 5 && plan.each.hdr.on && plan.k == (r.ms > 5 ? 1 : 2), "the host's plan counts what the engine opened with: %s", plan.why.c_str()); }
    }
    {   // Auto's enlarging goes before it
        Config c = plain; c.height = 540; c.width = 960; Costs().Give(KeyOf(on, c), { 5, 5, true }); c.outWidth = 1600; c.outHeight = 900; c.upscaler = Upscaler::Nis; c.film = film; c.hdr.emplace(CurveAt(5, 0), pm::YuvColour{}, false); c.hdrMayGo = true;
        EnlargeCosts().Give(EnlargeKeyOf(on, c), { 20 }); CurveCosts().Give(CurveKeyOf(on, c), { 20 }); CurveCosts().Give(CurveKeyOf(on, PlainSize(c)), { 8 });
        CHECK_MSG(MakeEngine(e, c, err) && e.Cfg().hdr && e.OutHeight() == 540 && !e.Larger().words.empty() && e.Light().words.empty(), "HDR and enlarging, room for one: %d lines, %s, \"%s\"; %s", e.OutHeight(), e.Cfg().hdr ? "HDR" : "no HDR", e.Larger().words.c_str(), err.c_str());
    }
    for (const bool byHand : { true, false }) {   // no time for HDR and grain removal both, each alone fits: the user's own grain removal goes before Auto's HDR; one that a default switched on goes, and says why. The film is in time either way
        constexpr double kGrainMs = 18, kHdrMs = 20; Config c = plain; c.height = byHand ? 592 : 576; c.deviceReadback = c.onCard = true; Costs().Give(KeyOf(on, c), { 5, 5, true }); c.film = film; c.hdr.emplace(CurveAt(5, 0), pm::YuvColour{}, false); c.hdrMayGo = true;
        CurveCosts().Give(CurveKeyOf(on, c), { kHdrMs }); c.grain.on = c.grain.allowCpu = true; c.grain.byHand = byHand; c.grain.fps = f.fps; CHECK(pm::test::GrainFilmsOn(on.name, "vulkan", on.driver, pm::cost_file::NowMs(), c.width, c.height, kGrainMs));
        const auto takes = [](const pm::GrainMs& g) { return std::abs(g.ms - kGrainMs) < 0.2 && !g.processor; }; const bool open = MakeEngine(e, c, err), hdr = open && e.Cfg().hdr; const pm::PortableAsk ask = AskOf(e); const pm::PortablePlan plan = pm::DecidePortable(ask);
        CHECK_MSG(open && hdr == !byHand && takes(ask.facts.grain) == byHand && (byHand ? e.Light().lack.why == "slow" : e.GrainLine().rfind("grain removal: off, too slow here: 18.0 ms a picture, 15.4 ms are left for it", 0) == 0 && plan.each.hdr.fits) && plan.costMs <= plan.budgetMs,
                  "no time for both, grain removal by %s: %s, %s, %.1f of %.1f ms, \"%s\"; %s", byHand ? "hand" : "default", hdr ? "HDR" : "no HDR", e.GrainLine().c_str(), plan.costMs, plan.budgetMs, e.Light().words.c_str(), err.c_str());
        const pm::GrainMs front = GrainBeside(c.grain, { c.width, c.height }, { c.width, c.height, pm::grain::ShownAs::Hdr(kHdrMs) }); CHECK_MSG(takes(front) == byHand, "... in front of an engine that shows HDR: %.1f ms%s", front.ms, front.processor ? " on the processor" : "");
    }
    // a film without added pictures leaves what its HDR took, under a key of its own and none other
    Pic a = Make(304, 172, 8, 0, 0), o(304, 172, 10); const YuvView v = a.View(); const YuvOut to = o.Out(); Config c; c.width = 304; c.height = 172; c.hdr.emplace(pm::hdr::SdrCurve{}, pm::YuvColour{}, false);   // a size no other film here has
    const auto known = [&] { return CurveCosts().Have(CurveKeyOf(on, c)).value_or(CurveCost{}).ms; }; const double before = known(); const bool played = PlayAtOne(e, c, v, to, err);
    CHECK_MSG(played && before == 0 && known() == 0 && MakeEngine(e, c, err) && known() > 0 && known() < 500 && !Costs().Have(KeyOf(on, c)) && !Costs().Have(KeyOf(on, Plain(c))), "a film in HDR at x1: %.3f ms %s", known(), err.c_str());
    if (on.cpu) return;
    // what the estimates say beside what it takes (printed, decides nothing)
    for (const int lines : { 1080, 2160 }) for (const int bits : { 8, 10 }) for (const Travel& way : kTravels) {
        Config p; p.width = lines * 16 / 9; p.height = lines; p.bits = bits; p.hudLock = 0; p.sourceSlots = p.outSlots = 1; way.To(p); p.hdr.emplace(pm::hdr::SdrCurve{}, pm::YuvColour{}, false); Engine one; if (!MakeEngine(one, p, err)) continue;
        const double first = CostsOf(one.Device(), one.Cfg()).each.hdr.ms; const auto is = CalibrateCurve(one, &err); std::printf("  HDR at %d lines, %d bit%s%s: %.2f ms estimated, %.2f measured %s\n", lines, bits, way.deviceReadback ? ", on the card" : "", way.semiPlanar ? ", interleaved" : "", first, is ? is->ms : 0, is ? "" : err.c_str());
    }
}

LOGIC_MODULE(hdr_film) { OnDevice(lt_counts_, [&] { TestHdrFilm(lt_counts_); TestBus(lt_counts_); }); }
LOGIC_MODULE(hdr) { OnDevice(lt_counts_, [&] { TestLastWays(lt_counts_, 8, false, Last::Hdr); }); }
LOGIC_MODULE(hdr_card) { OnDevice(lt_counts_, [&] { TestLastWays(lt_counts_, 8, true, Last::Hdr); }); }
LOGIC_MODULE(hdr_deep) { OnDevice(lt_counts_, [&] { TestLastWays(lt_counts_, 10, false, Last::Hdr); }); }
LOGIC_MODULE(hdr_deep_card) { OnDevice(lt_counts_, [&] { TestLastWays(lt_counts_, 10, true, Last::Hdr); }); }
LOGIC_MODULE(seen) { OnDevice(lt_counts_, [&] { for (const bool card : { false, true }) TestLastWays(lt_counts_, 8, card, Last::Seen); }); }
LOGIC_MODULE(seen_deep) { OnDevice(lt_counts_, [&] { for (const bool card : { false, true }) TestLastWays(lt_counts_, 10, card, Last::Seen); }); }
LOGIC_MODULE(seen_hdr) { OnDevice(lt_counts_, [&] { for (const int bits : { 8, 10 }) TestLastWays(lt_counts_, bits, bits == 10, Last::Both); }); }
LOGIC_MODULE(seen_hard) { OnDevice(lt_counts_, [&] { TestHard(lt_counts_, 8); }); }
LOGIC_MODULE(seen_hard_deep) { OnDevice(lt_counts_, [&] { TestHard(lt_counts_, 10); }); }
LOGIC_MODULE(seen_film) { OnDevice(lt_counts_, [&] { TestSeenFilm(lt_counts_); }); }
LOGIC_MODULE(hdr_limiter) { OnDevice(lt_counts_, [&] { TestHdrLimiter(lt_counts_); }); }
#ifdef _WIN32
LOGIC_MODULE(hdr_core_deep) { OnDevice(lt_counts_, [&] { TestHdrCore(lt_counts_, 10); }); }
LOGIC_MODULE(hdr_core) { OnDevice(lt_counts_, [&] { TestHdrCore(lt_counts_, 8); }); }   // beside the core's own stage, which is Direct3D's
#endif
LOGIC_TOOL(hdr)   // a film in HDR as this engine hands it out, for a look or beside another engine's: raw planar 4:2:0 in, 10-bit planar out, every picture one after the other
{
    if (argc < 7) { std::printf("gpu_test --tool hdr <width> <height> <bits> <film.yuv> <out.yuv> <times> <screen's peak> [matrix 1|6|9] [dither 0|1]\n"); return 2; }
    Config c; c.width = std::atoi(argv[0]); c.height = std::atoi(argv[1]); c.bits = std::atoi(argv[2]); c.hudLock = 0; const int matrix = argc > 7 ? std::atoi(argv[7]) : 1; c.hdr.emplace(pm::hdr::SdrCurveFor(float(std::atof(argv[5])), float(std::atof(argv[6])), 0, false), pm::YuvColour{ matrix, 1 }, matrix == 9); c.hdr->curve.dither = argc <= 8 || std::atoi(argv[8]) != 0;
    std::FILE *in = std::fopen(argv[3], "rb"), *out = std::fopen(argv[4], "wb"); Engine e; std::string err; bool ok = in && out && MakeEngine(e, c, err); int i = 0;
    for (Pic p(c.width, c.height, c.bits); ok; ++i) {
        YuvView v = p.View(); bool whole = true; for (auto& b : p.bytes) whole = whole && std::fread(b.data(), 1, b.size(), in) == b.size(); if (!whole) break;
        v.at = 417083ll * i; const int s = e.Upload(v, err); int n = -1; uint64_t tk = 0; ok = s >= 0 && e.Real(s, n, tk, err) && e.Wait(tk, err); if (!ok) break; e.ReleaseSlot(s);
        Pic o(c.width, c.height, 10); const YuvOut to = o.Out(); e.Read(n, to); for (auto& b : o.bytes) std::fwrite(b.data(), 1, b.size(), out); std::printf("picture %d: the limiter leaves %.4f of %.4f\n", i, e.CurveGain(), c.hdr->curve.gain);
    }
    if (in) std::fclose(in); if (out) std::fclose(out); std::printf("%d pictures %s\n", i, err.c_str()); return ok && i ? 0 : 1;
}
