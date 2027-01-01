// pushmpc-nvvfx-selftest: the RTX 30 VFG gate (nvl_selftest.h) and a smoke test of the Linux NVIDIA backend.
//   pushmpc-nvvfx-selftest [--gate] [--ampere] [--hud] [--case WORDS] [--pictures DIR] [--device N] [--runtime DIR] [--quiet]
// Without --ampere: VFG as NVIDIA ships it (Ada / Blackwell / Hopper), every stage in the engine a player runs (kCases;
// --case: only those whose name has these words, --pictures: their planes as files), then HUD Lock's kernels against the rule. With
// --ampere: through the RTX 30 compatibility only; the result is cached for Auto. --hud: HUD Lock's kernels only (needs
// just the driver: the rule's golden sequence on this GPU, exact mismatch counts). --gate: Setup's call, the --ampere run
// only where this card needs it and has no answer yet. Exit 0 = plausible output / exact
// match, 1 = implausible, mismatching or failed, 2 = cannot run here.
#include "../../base/env.h"   // the one environment reader
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "nvl_engine.h"
#include "nvl_host.h"   // W
#include "nvl_os.h"
#include "nvl_selftest.h"
#include "../portable/vision_rows.h"   // Colour vision assist by the processor

using namespace pmvs::nvl;

namespace {
// ---- the engine as a player runs it, one case a stage: a drawn film whose picture is known at every place, size and moment
struct Case {
    const char* name; int w, h, bits = 8; pm::YuvColour is = {};
    int k = 1; bool flow = false; int outW = 0, outH = 0; pm::SrWay way = pm::SrWay::Once; pm::Extent via = {};
    bool hdrFilm = false, toHdr = false, cut = false, onCard = false, fine = false;   // onCard: the film comes as a decoder's own frames on the card, and leaves so; fine: it is stripes that 8 bits cannot tell apart
};
constexpr pm::YuvColour kTv709{}, kFull601{ pm::YuvColour::kBt601, pm::YuvColour::kFull }, kTv2020{ pm::YuvColour::kBt2020, pm::YuvColour::kLimited };
constexpr Case kCases[] = {
    { .name = "as it came, 709 limited", .w = 320, .h = 180 },
    { .name = "as it came, 601 full", .w = 320, .h = 180, .is = kFull601 },
    { .name = "as it came, HDR film, 10 bits", .w = 320, .h = 180, .bits = 10, .is = kTv2020, .hdrFilm = true },
    { .name = "added x2, small", .w = 320, .h = 180, .k = 2 },
    { .name = "added x4 past a cut", .w = 640, .h = 360, .k = 4, .cut = true },
    { .name = "on the card, added x2 past a cut, small", .w = 320, .h = 180, .k = 2, .cut = true, .onCard = true },
    { .name = "on the card, enlarged, HDR film, 10 bits", .w = 640, .h = 360, .bits = 10, .is = kTv2020, .outW = 1280, .outH = 720, .hdrFilm = true, .onCard = true },
    { .name = "added x3, 601 full", .w = 1920, .h = 1080, .is = kFull601, .k = 3 },
    { .name = "added x4, HDR film, 10 bits", .w = 1920, .h = 1080, .bits = 10, .is = kTv2020, .k = 4, .hdrFilm = true },
    { .name = "optical flow x2, small", .w = 320, .h = 180, .k = 2, .flow = true },
    { .name = "optical flow x4 past a cut", .w = 1920, .h = 1080, .k = 4, .flow = true, .cut = true },
    { .name = "enlarged, small", .w = 320, .h = 180, .outW = 640, .outH = 360 },
    { .name = "enlarged, HDR film, 10 bits", .w = 640, .h = 360, .bits = 10, .is = kTv2020, .outW = 1280, .outH = 720, .hdrFilm = true },
    { .name = "enlarged, 10 bits", .w = 320, .h = 180, .bits = 10, .outW = 640, .outH = 360 },
    { .name = "stripes finer than 8 bits, enlarged", .w = 320, .h = 180, .bits = 10, .outW = 640, .outH = 360, .fine = true },
    { .name = "stripes finer than 8 bits, HDR made", .w = 320, .h = 180, .bits = 10, .toHdr = true, .fine = true },
    { .name = "enlarged past the output and back, 10 bits", .w = 640, .h = 360, .bits = 10, .outW = 1280, .outH = 720, .way = pm::SrWay::Above, .via = { 1920, 1080 } },
    { .name = "enlarged in two steps", .w = 640, .h = 360, .outW = 1920, .outH = 1080, .way = pm::SrWay::TwoSteps, .via = { 1280, 720 } },
    { .name = "enlarged past the output and back", .w = 640, .h = 360, .outW = 1280, .outH = 720, .way = pm::SrWay::Above, .via = { 1920, 1080 } },
    { .name = "HDR made, small", .w = 320, .h = 180, .toHdr = true },
    { .name = "on the card, enlarged, HDR made, 10 bits", .w = 640, .h = 360, .bits = 10, .outW = 1280, .outH = 720, .toHdr = true, .onCard = true },
    { .name = "enlarged, HDR made, added x2 past a cut", .w = 1920, .h = 1080, .k = 2, .outW = 3840, .outH = 2160, .toHdr = true, .cut = true },
};
constexpr int kFilm = 4, kCutAt = 2;   // pictures of a case, and the first behind its cut
constexpr float kPeak = 1000;
constexpr double kOffMost = 1.5, kGreyMost = 2, kSdrWhite = 203, kPeakSpare = 1.05, kPlaceMost = 0.25, kFar = 1.0 / 160;   // how far a picture may be off (codes of 8 bits; a network that enlarges draws its own detail), a grey from grey, what HDR's white lies between; how far its colour may stand from its light (pixels: half of the way to the middle between two columns), and how far right and left Place looks (shares of the width)
constexpr int kFine[] = { 502, 505 }, kFineWide = 4;   // the stripes' light in codes of 10 bits: in R'G'B' of 8 bits both are 128; how many stripes there are: wide ones, for a network that enlarges irons out faint fine lines
constexpr double kFineLeast = 2, kFineLeastHdr = 0.5;  // codes of 10 bits they have to stay apart: 3 of a film enlarged, and in HDR, which spreads its codes over far more light, 1.16 (measured)
constexpr int kGreys = 16, kSlotMs = 30000, kPlanes = 3;
// what is drawn: each colour's middle, how often it swings across, down, and from where; the disc and its stripes; the other shot
struct Swing { double mid, across, down, from; };
constexpr Swing kGround[] = { { 0.38, 1.5, 0, 0.3 }, { 0.42, 0, 1.2, 0.1 }, { 0.45, 1, 1, 0.25 } };
constexpr double kSwing = 0.2, kTurn = 6.283185307179586, kWide = 16.0 / 9, kDiscX = 0.62, kDiscY = 0.55, kDiscStep = 0.03, kDiscR = 0.2, kSoft = 3, kStripes = 9, kSlant = 0.6;
constexpr float kStripe[][2] = { { 0.55f, 0.35f }, { 0.75f, -0.4f }, { 0.2f, 0.1f } }, kOtherTop = 0.95f, kOtherShare = 0.6f;

struct Rgb { float c[3]; };
// (u, v): the place, 0..1; t: the moment, in pictures of the film. Soft colours that stand still, a striped disc that moves; behind a cut another shot. HDR made of it is judged on greys: a ramp above, colours below, the same from both sides: what HDR does to a colour is then no step to the right (Place)
Rgb Drawn(const Case& c, double u, double v, double t, int w)
{
    const bool other = c.cut && t >= kCutAt; const auto shot = [&](float x) { return other ? kOtherTop - x * kOtherShare : x; };
    if (c.toHdr && v < 0.5) { const float g = shot(float(std::floor(u * kGreys) / (kGreys - 1))); return { { g, g, g } }; }
    if (c.toHdr) u = 0.5 - std::fabs(u - 0.5);
    const double dx = u * kWide - kDiscX - kDiscStep * t, dy = v - kDiscY, in = std::clamp((kDiscR - std::sqrt(dx * dx + dy * dy)) * w / kSoft, 0.0, 1.0), stripe = 0.5 + 0.5 * std::sin(kTurn * kStripes * (dx + kSlant * dy));
    Rgb p; for (int i = 0; i < kPlanes; ++i) { const Swing& g = kGround[i]; p.c[i] = shot(float((g.mid + kSwing * std::sin(kTurn * (g.across * u + g.down * v + g.from))) * (1 - in) + (kStripe[i][0] + kStripe[i][1] * stripe) * in)); }
    return p;
}
struct Planes { int w = 0, h = 0; std::vector<uint16_t> p[3]; };
// the colour stands on the light's even columns, between two rows, in a film as in what comes out; right: the whole picture taken that many pixels further right
Planes Paint(const Case& c, int w, int h, double t, const pm::YuvColour& is, int bits, double right = 0)
{
    Planes o{ w, h, {} }; const Coeffs k = MatrixCoeffs(is.matrix); const pm::YuvCodes codes = pm::CodesOf(is.range, bits); float Y, cb, cr;
    if (c.fine) { for (int i = 0; i < w * h; ++i) o.p[0].push_back(uint16_t(kFine[i % w * kFineWide / w % 2])); for (int n = 1; n < kPlanes; ++n) o.p[n].assign(size_t(w / 2) * (h / 2), uint16_t(codes.mid)); return o; }
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const Rgb p = Drawn(c, (x + 0.5 + right) / w, (y + 0.5) / h, t, w); RgbToYuv(k, p.c[0], p.c[1], p.c[2], Y, cb, cr); o.p[0].push_back(uint16_t(CodeY(Y, codes))); }
    for (int y = 0; y < h / 2; ++y) for (int x = 0; x < w / 2; ++x) { const Rgb p = Drawn(c, (2 * x + 0.5 + right) / w, (2 * y + 1.0) / h, t, w); RgbToYuv(k, p.c[0], p.c[1], p.c[2], Y, cb, cr); o.p[1].push_back(uint16_t(CodeC(cb, codes))); o.p[2].push_back(uint16_t(CodeC(cr, codes))); }
    return o;
}
Planes Taken(const OutView& v)
{
    Planes o{ v.width, v.height, {} };
    for (int i = 0; i < kPlanes; ++i) for (int y = 0; y < (i ? v.height / 2 : v.height); ++y) for (int x = 0; x < (i ? v.width / 2 : v.width); ++x) { const uint8_t* row = v.data[i] + v.pitch[i] * size_t(y); o.p[i].push_back(v.bits > 8 ? reinterpret_cast<const uint16_t*>(row)[x] : row[x]); }
    return o;
}
// a decoder that has its frames on the card, in a context of its own: NV12, or P010 with the codes in the top bits
class Decoder {
public:
    ~Decoder() { if (!m_ctx) return; cu.cuCtxPushCurrent(m_ctx); for (Frame& f : m_f) for (CUdeviceptr p : { f.y, f.uv }) if (p) cu.cuMemFree(p); if (m_st) cu.cuStreamDestroy(m_st); CUcontext x; cu.cuCtxPopCurrent(&x); m_gone(m_ctx); }
    bool Open(int device, std::string& why)
    {
        CUdevice d = 0; if (!cu.Load(why)) return false;
        const auto make = reinterpret_cast<CUresult (*)(CUcontext*, unsigned, CUdevice)>(os::Sym(cu.lib, "cuCtxCreate_v2")); m_gone = reinterpret_cast<CUresult (*)(CUcontext)>(os::Sym(cu.lib, "cuCtxDestroy_v2"));
        CUcontext x; if (!make || !m_gone || cu.cuDeviceGet(&d, device) != CUDA_SUCCESS || make(&m_ctx, 0, d) != CUDA_SUCCESS || cu.cuStreamCreate(&m_st, CU_STREAM_NON_BLOCKING) != CUDA_SUCCESS || cu.cuCtxPopCurrent(&x) != CUDA_SUCCESS) { why = "no context for the decoder"; return false; }
        return true;
    }
    bool Give(const Planes& p, int bits, DevFrame& to)
    {
        std::vector<uint16_t> wide[2]; const int up = bits > 8 ? 6 : 0; for (uint16_t v : p.p[0]) wide[0].push_back(uint16_t(v << up)); for (size_t i = 0; i < p.p[1].size(); ++i) for (int n = 1; n < kPlanes; ++n) wide[1].push_back(uint16_t(p.p[n][i] << up));
        std::vector<uint8_t> narrow[2]; for (int i = 0; i < 2; ++i) if (bits == 8) narrow[i].assign(wide[i].begin(), wide[i].end());
        if (!Room(m_f[0], p.w, p.h, bits, to)) return false;
        const void* host[2] = { bits > 8 ? static_cast<const void*>(wide[0].data()) : narrow[0].data(), bits > 8 ? static_cast<const void*>(wide[1].data()) : narrow[1].data() };
        return Copy(m_f[0], p.w, p.h, bits, const_cast<void* const*>(reinterpret_cast<const void* const*>(host)), true);
    }
    bool Room(int w, int h, int bits, DevFrame& to) { return Room(m_f[1], w, h, bits, to); }   // a frame of its pool for a finished picture
    bool Take(int w, int h, int bits, Planes& o)
    {
        std::vector<uint8_t> b[2]; const size_t bps = bits > 8 ? 2 : 1; for (int i = 0; i < 2; ++i) b[i].resize(size_t(w) * bps * size_t(i ? h / 2 : h)); void* host[2] = { b[0].data(), b[1].data() };
        if (!Copy(m_f[1], w, h, bits, host, false)) return false;
        o = { w, h, {} }; const auto at = [&](int i, size_t n) { return bits > 8 ? uint16_t(reinterpret_cast<const uint16_t*>(b[i].data())[n] >> 6) : uint16_t(b[i][n]); };
        for (size_t n = 0; n < size_t(w) * h; ++n) o.p[0].push_back(at(0, n));
        for (size_t n = 0; n < size_t(w) * h / 2; ++n) o.p[1 + n % 2].push_back(at(1, n));
        return true;
    }
private:
    struct Frame { CUdeviceptr y = 0, uv = 0; size_t yPitch = 0, uvPitch = 0; };
    bool Room(Frame& f, int w, int h, int bits, DevFrame& to)
    {
        const size_t row = size_t(w) * (bits > 8 ? 2 : 1); CUcontext x; if (cu.cuCtxPushCurrent(m_ctx) != CUDA_SUCCESS) return false;
        const bool ok = f.y || (cu.cuMemAllocPitch(&f.y, &f.yPitch, row, size_t(h), 4) == CUDA_SUCCESS && cu.cuMemAllocPitch(&f.uv, &f.uvPitch, row, size_t(h / 2), 4) == CUDA_SUCCESS); cu.cuCtxPopCurrent(&x);
        to = {}; to.ctx = m_ctx; to.stream = m_st; to.y = f.y; to.uv = f.uv; to.yPitch = f.yPitch; to.uvPitch = f.uvPitch; to.width = w; to.height = h; to.p010 = bits > 8; return ok;
    }
    bool Copy(Frame& f, int w, int h, int bits, void* const* host, bool up)
    {
        const size_t row = size_t(w) * (bits > 8 ? 2 : 1); CUcontext x; bool ok = cu.cuCtxPushCurrent(m_ctx) == CUDA_SUCCESS;
        for (int i = 0; ok && i < 2; ++i) {
            CUDA_MEMCPY2D m{}; m.WidthInBytes = row; m.Height = size_t(i ? h / 2 : h); const CUdeviceptr card = i ? f.uv : f.y; const size_t pitch = i ? f.uvPitch : f.yPitch;
            if (up) { m.srcMemoryType = CU_MEMORYTYPE_HOST; m.srcHost = host[i]; m.srcPitch = row; m.dstMemoryType = CU_MEMORYTYPE_DEVICE; m.dstDevice = card; m.dstPitch = pitch; }
            else { m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = card; m.srcPitch = pitch; m.dstMemoryType = CU_MEMORYTYPE_HOST; m.dstHost = host[i]; m.dstPitch = row; }
            ok = cu.cuMemcpy2DAsync(&m, m_st) == CUDA_SUCCESS;
        }
        ok = ok && cu.cuStreamSynchronize(m_st) == CUDA_SUCCESS; cu.cuCtxPopCurrent(&x); return ok;
    }
    CudaApi cu; CUcontext m_ctx = nullptr; CUstream m_st = nullptr; Frame m_f[2]; CUresult (*m_gone)(CUcontext) = nullptr;
};
// the mean difference of a plane, in codes of 8 bits
double Off(const Planes& a, const Planes& b, int plane, int bits) { double d = 0; for (size_t i = 0; i < a.p[plane].size(); ++i) d += std::abs(int(a.p[plane][i]) - int(b.p[plane][i])); return d / double(a.p[plane].size()) / (1 << (bits - 8)); }

// how far apart the stripes are, over the middle half of each
double Apart(const Planes& x)
{
    double sum[2] = {}, n[2] = {}; for (size_t i = 0; i < x.p[0].size(); ++i) { const int at = int(i % size_t(x.w)) * kFineWide * 4 / x.w; if (at % 4 == 1 || at % 4 == 2) { sum[at / 4 % 2] += x.p[0][i]; ++n[at / 4 % 2]; } }
    return sum[1] / n[1] - sum[0] / n[0];
}
// how far right of its place in the film a plane is taken, in pixels of the picture: got = gain * film + step * (the film as far right - as far left) + rest, by least squares; from: the first row of it that counts, a share
double Place(const Planes& got, const Planes& film, const Planes& right, const Planes& left, int plane, double aside, double from)
{
    const auto &g = got.p[plane], &f = film.p[plane], &r = right.p[plane], &l = left.p[plane]; const size_t first = size_t(double(g.size()) * from); const double n = double(g.size() - first); double G = 0, F = 0, D = 0, ff = 0, dd = 0, fd = 0, gf = 0, gd = 0;
    for (size_t i = first; i < g.size(); ++i) { G += g[i]; F += f[i]; D += double(r[i]) - l[i]; }
    for (size_t i = first; i < g.size(); ++i) { const double a = g[i] - G / n, b = f[i] - F / n, d = double(r[i]) - l[i] - D / n; ff += b * b; dd += d * d; fd += b * d; gf += a * b; gd += a * d; }
    return 2 * aside * (gd * ff - gf * fd) / (gf * dd - gd * fd);
}

// a case in the engine: its film handed in picture by picture, and what comes out
struct Played {
    const Case& c; EngineConfig cfg; Decoder dec; Engine e; std::string err; int bits = 8;   // bits: what the case has to come out in
    explicit Played(const Case& of) : c(of)
    {
        Plan& p = cfg.plan;
        cfg.srcW = c.w; cfg.srcH = c.h; cfg.bits = c.bits; cfg.srcHdr = c.hdrFilm; cfg.as = pm::HandedOut(c.is.matrix, c.is.range, c.toHdr); cfg.hdrPeak = kPeak;
        p.k = c.k; p.nvof = c.flow; p.hudLock = c.k >= 2 ? 2 : 0; p.vsr = c.outW > 0; p.outW = p.vsr ? c.outW : c.w; p.outH = p.vsr ? c.outH : c.h; p.vsrLevel = p.vsrQuality = 4; p.way = c.way; p.via = c.via; p.hdr = c.toHdr; cfg.deviceOut = c.onCard;
        bits = c.hdrFilm || c.toHdr || c.bits > 8 ? 10 : 8;
    }
    bool Open(const GpuInfo& g, std::string& words)
    {
        if (c.onCard && !dec.Open(g.device, words)) return false;
        if (!e.Open(g, cfg, err)) { words = "open: " + err; return false; }
        if (e.Config().plan.way != c.way) { words = e.Describe(); return false; }   // it went on without the way that was asked for
        return true;
    }
    bool Put(int i, std::string& words)   // picture i of the film
    {
        const Planes film = Paint(c, c.w, c.h, i, c.is, c.bits); std::vector<uint8_t> bytes[3]; SrcView v; v.width = c.w; v.height = c.h; v.bits = c.bits; v.fmt = { c.bits, c.is.range == pm::YuvColour::kFull, c.is.matrix };
        for (int n = 0; n < kPlanes; ++n) {
            if (c.bits > 8) { v.data[n] = reinterpret_cast<const uint8_t*>(film.p[n].data()); v.stride[n] = (n ? c.w / 2 : c.w) * 2; }
            else { bytes[n].assign(film.p[n].begin(), film.p[n].end()); v.data[n] = bytes[n].data(); v.stride[n] = n ? c.w / 2 : c.w; }
        }
        const int par = i & 1; const bool pair = i > 0;
        DevFrame on; if (c.onCard && !dec.Give(film, c.bits, on)) { words = "the decoder's own copy failed"; return false; }
        on.fmt = v.fmt;
        if (!(c.onCard ? e.UploadDevice(on, par, err) : e.Upload(v, par, err)) || !e.HudPair(pair, err) || (pair && !e.Flow(par, err)) || !e.Guard(par, pair, err)) { words = "picture " + std::to_string(i) + ": " + err; return false; }
        return true;
    }
    int Made(int i, int j) { return e.Generate(i & 1, j, c.k, j == 1, err); }   // picture j of those between i - 1 and i
    bool Take(int slot, const char* what, Planes& to, std::string& words)
    {
        const Plan& p = cfg.plan;
        if (slot < 0 || !e.Wait(slot, kSlotMs)) { words = std::string(what) + ": " + (slot < 0 ? err : "did not finish"); return false; }
        if (const OutView v = e.View(slot); v.width != p.outW || v.height != p.outH || v.bits != bits) {
            words = std::string(what) + " came out as " + std::to_string(v.width) + "x" + std::to_string(v.height) + " of " + std::to_string(v.bits) + " bits, not " + std::to_string(p.outW) + "x" + std::to_string(p.outH) + " of " + std::to_string(bits); return false;
        }
        DevFrame out; const bool got = !c.onCard || (dec.Room(p.outW, p.outH, bits, out) && e.CopyOut(slot, out, err) && dec.Take(p.outW, p.outH, bits, to)); if (!c.onCard) to = Taken(e.View(slot));
        e.Release(slot); if (!got) words = std::string(what) + " into the decoder's frame: " + err;
        return got;
    }
};

// Colour vision assist: each picture that leaves with it is the one without it put through the processor's step (vision_rows.h, which the contract tests hold to the truth in doubles), at most a code off, a block
// without colour to the code; switched on, to another kind and strength, and off again while the film runs: the next picture has it, or is the old one to the bit. light: how the film holds light
bool RunSeen(const GpuInfo& g, const Case& c, pm::Light light, std::string& words)
{
    Played x(c); if (!x.Open(g, words)) return false;
    constexpr double kMost = 1; const pm::YuvColour as = *x.cfg.as; const pm::YuvCodes codes = pm::CodesOf(as.range, x.bits); const double unit = double(1 << (x.bits - 8));
    const pm::vision::Rows step({ as, c.toHdr ? pm::Light::Pq : light, x.bits }, 2); double worst[2] = {}; size_t greys = 0, moved = 0, blocks = 0, other = 0; int before = 0, pictures = 0;
    const auto judge = [&](const Planes& off, const Planes& on, const pm::vision::Wish& w, bool made) {
        const int cw = off.w / 2, ch = off.h / 2, bytes = x.bits > 8 ? 2 : 1; std::vector<uint8_t> b[kPlanes]; Planes want = off;
        for (int n = 0; n < kPlanes; ++n) { b[n].resize(off.p[n].size() * size_t(bytes)); for (size_t i = 0; i < off.p[n].size(); ++i) std::memcpy(&b[n][i * size_t(bytes)], &off.p[n][i], size_t(bytes)); }
        step({ b[0].data(), ptrdiff_t(off.w) * bytes, b[1].data(), b[2].data(), ptrdiff_t(cw) * bytes }, off.w, ch * 2, w);
        for (int n = 0; n < kPlanes; ++n) for (size_t i = 0; i < off.p[n].size(); ++i) std::memcpy(&want.p[n][i], &b[n][i * size_t(bytes)], size_t(bytes));
        for (size_t i = 0; i < off.p[1].size(); ++i) {
            const size_t at = i / size_t(cw) * 2 * size_t(off.w) + i % size_t(cw) * 2, px[4] = { at, at + 1, at + size_t(off.w), at + size_t(off.w) + 1 };
            const bool grey = off.p[1][i] == codes.mid && off.p[2][i] == codes.mid; int d = 0, by = 0;
            const auto look = [&](int n, size_t k) { d = std::max(d, std::abs(int(on.p[n][k]) - int((grey ? off : want).p[n][k]))); by = std::max(by, std::abs(int(want.p[n][k]) - int(off.p[n][k]))); };
            look(1, i); look(2, i); for (const size_t k : px) look(0, k);
            if (grey) { ++greys; moved += d > 0; } else worst[made] = std::max(worst[made], d / unit);
            ++blocks; other += by > 2 * unit;   // the assist has something to do here
        }
    };
    const auto both = [&](auto&& slot, const char* what, const pm::vision::Wish& w, bool made) {
        Planes off, on, again;
        for (Planes* to : { &off, &on, &again }) { x.e.See(to == &on ? w : pm::vision::Wish{}, light); if (!x.Take(slot(), what, *to, words)) return false; }
        judge(off, on, w, made); ++pictures; for (int n = 0; n < kPlanes; ++n) if (off.p[n] != again.p[n]) { ++before; break; }
        return true;
    };
    for (int i = 0; i < kFilm; ++i) {
        const pm::vision::Wish w{ pm::vision::Kind(1 + i % 3), uint32_t(100 - 25 * (i % 4)) };
        if (!x.Put(i, words)) return false;
        for (int j = 1; i && j < c.k; ++j) if (!both([&] { return x.Made(i, j); }, "a made picture", w, true)) return false;
        if (!both([&] { return x.e.Emit(i & 1, x.err); }, "a picture of the film", w, false)) return false;
    }
    words = pm::Printed("off by %.2f codes of 8 bits at most in the film's pictures, %.2f in the made ones; %zu of %zu blocks moved; %zu greys, %zu of them not as they were; off again and not the old picture: %d of %d", worst[0], worst[1], other, blocks, greys, moved, before, pictures);
    return worst[0] <= kMost && worst[1] <= kMost && !moved && !before && (c.fine ? greys > 0 : other > blocks / 10);
}

// true: every picture is the one the film has at that place and moment; words: the worst of each figure
bool RunCase(const GpuInfo& g, const Case& c, const std::string& pictures, std::string& words)
{
    Played x(c); if (!x.Open(g, words)) return false;
    const EngineConfig& cfg = x.cfg; Engine& e = x.e; const int bits = x.bits;
    bool ok = true; double worst[3] = {}, place[2] = {}, apart = HUGE_VAL; int wrongMoment = 0, notHeld = 0; std::vector<Planes> real;
    const auto take = [&](int slot, const char* what, int i, int j, Planes& to) {
        if (!x.Take(slot, what, to, words)) return false;
        if (pictures.empty()) return true;
        std::string name = c.name; for (char& x : name) if (!std::isalnum(static_cast<unsigned char>(x))) x = '_';
        FILE* f = std::fopen((pictures + "/" + name + "_" + std::to_string(i) + "_" + std::to_string(j) + "_" + std::to_string(to.w) + "x" + std::to_string(to.h) + "_" + std::to_string(bits) + "_" + std::to_string(cfg.as->matrix) + "_" + std::to_string(cfg.as->range) + ".yuv16").c_str(), "wb");
        if (f) { for (const auto& plane : to.p) std::fwrite(plane.data(), 2, plane.size(), f); std::fclose(f); }
        return true;
    };
    const auto judge = [&](const Planes& got, double t, bool made) {
        if (c.fine) { apart = std::min(apart, Apart(got)); return; }
        const auto film = [&](double right) { return Paint(c, got.w, got.h, t, *cfg.as, bits, right); };
        const double aside = kFar * got.w, from = c.toHdr ? 0.5 : 0; const Planes want = film(0), right = film(aside), left = film(-aside); const double light = Place(got, want, right, left, 0, aside, from);
        for (int i = 1; i < kPlanes; ++i) if (const double d = Place(got, want, right, left, i, aside, from) - light; !(std::fabs(d) <= std::fabs(place[made]))) place[made] = d;
        if (c.toHdr) return;
        for (int i = 0; i < kPlanes; ++i) worst[i] = std::max(worst[i], Off(got, want, i, bits));
    };
    for (int i = 0; i < kFilm; ++i) {
        const bool pair = i > 0, held = c.cut && i == kCutAt;
        if (!x.Put(i, words)) return false;
        std::vector<Planes> made(size_t(pair ? c.k - 1 : 0)); Planes now;
        for (int j = 1; j <= int(made.size()); ++j) if (!take(x.Made(i, j), "a made picture", i, j, made[size_t(j - 1)])) return false;
        if (!take(e.Emit(i & 1, x.err), "a picture of the film", i, 0, now)) return false;
        judge(now, i, false);
        for (int j = 1; j <= int(made.size()); ++j) {
            const Planes& got = made[size_t(j - 1)];
            if (held) { for (int n = 0; n < kPlanes; ++n) if (got.p[n] != real.back().p[n]) { ++notHeld; break; } continue; }
            judge(got, i - 1 + double(j) / c.k, true);
            if (c.toHdr) { wrongMoment += Off(got, real.back(), 0, bits) > Off(now, real.back(), 0, bits) || Off(got, now, 0, bits) > Off(now, real.back(), 0, bits); continue; }   // between the two
            int nearest = 0; double least = HUGE_VAL; for (int n = 0; n <= c.k; ++n) if (const double d = Off(got, Paint(c, got.w, got.h, i - 1 + double(n) / c.k, *cfg.as, bits), 0, bits); d < least) { least = d; nearest = n; }
            wrongMoment += nearest != j;
        }
        real.push_back(std::move(now));
    }
    const uint64_t cuts = e.GuardCuts(); char b[400];
    if (c.fine) { std::snprintf(b, sizeof(b), "%d codes of 10 bits apart, they come out %.2f apart; ", kFine[1] - kFine[0], apart); words = b + e.Describe(); return apart > (c.toHdr ? kFineLeastHdr : kFineLeast); }
    ok = !wrongMoment && !notHeld && (c.k < 2 || !e.HasGpuGuard() || cuts == (c.cut ? 1u : 0u));
    if (c.toHdr) {
        // the greys: each brighter than the one before, without a colour, the brightest no brighter than was asked for
        const Planes& x = real.front(); double before = -1, colour = 0; bool rises = true; const pm::YuvCodes codes = pm::CodesOf(cfg.as->range, bits);
        const auto at = [&](int plane, int step) { const int w = plane ? x.w / 2 : x.w, y = (plane ? x.h / 2 : x.h) / 4; return double(x.p[plane][size_t(y) * w + size_t((step + 0.5) * w / kGreys)]); };
        for (int s = 0; s < kGreys; ++s) { const double Y = at(0, s); rises = rises && Y > before; before = Y; for (int n = 1; n < kPlanes; ++n) colour = std::max(colour, std::fabs(at(n, s) - codes.mid) / 4); }
        const double white = 10000.0 * ToLight(float((before - codes.black) / codes.luma), true);
        std::snprintf(b, sizeof(b), "HDR of it: greys rise %d, their colour at most %.2f codes, white %.0f cd/m2 of %.0f asked; not between its neighbours %d, not held at the cut %d, cuts %d", rises, colour, white, kPeak, wrongMoment, notHeld, int(cuts));
        ok = ok && e.OutHdr() && rises && colour < kGreyMost && white > kSdrWhite && white < kPeakSpare * kPeak;
    } else {
        std::snprintf(b, sizeof(b), "off by %.2f in Y, %.2f and %.2f in colour at most; of another moment %d, not held at the cut %d, cuts %d", worst[0], worst[1], worst[2], wrongMoment, notHeld, int(cuts));
        ok = ok && std::max({ worst[0], worst[1], worst[2] }) < kOffMost;
    }
    ok = ok && std::fabs(place[0]) < kPlaceMost && std::fabs(place[1]) < kPlaceMost; words = b;
    std::snprintf(b, sizeof(b), "; colour %+.2f px beside its light in the film's pictures, %+.2f in the made ones; ", place[0], place[1]);
    words += b + e.Describe();
    return ok;
}
}   // namespace

int main(int argc, char** argv)
{
    bool ampere = false, quiet = false, gpu = false, hudOnly = false, gate = false;
    int device = -1;
    std::string runtime, only, pictures;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--ampere")) ampere = true;
        else if (!std::strcmp(argv[i], "--quiet")) quiet = true;
        else if (!std::strcmp(argv[i], "--gate")) gate = true;
        else if (!std::strcmp(argv[i], "--gpu")) gpu = true;
        else if (!std::strcmp(argv[i], "--hud")) hudOnly = true;
        else if (!std::strcmp(argv[i], "--device") && i + 1 < argc) device = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--runtime") && i + 1 < argc) runtime = argv[++i];
        else if (!std::strcmp(argv[i], "--case") && i + 1 < argc) only = argv[++i];
        else if (!std::strcmp(argv[i], "--pictures") && i + 1 < argc) pictures = argv[++i];
        else { std::fprintf(stderr, "usage: %s [--gpu] [--gate] [--ampere] [--hud] [--case WORDS] [--pictures DIR] [--device N] [--runtime DIR] [--quiet]\n", argv[0]); return 2; }
    }
    // the GPU only on purpose: --ampere (Auto's own call from the plugin), --gpu / --hud (a tester), PUSHMPC_TEST_GPU=1 (CI)
    const char* allow = pm_env("PUSHMPC_TEST_GPU");
    if (!ampere && !gpu && !gate && !hudOnly && !(allow && !std::strcmp(allow, "1"))) { std::fprintf(stderr, "pass --gpu to run the self-test on this machine's GPU\n"); return 2; }
    if (std::none_of(std::begin(kCases), std::end(kCases), [&](const Case& c) { return std::strstr(c.name, only.c_str()); })) { std::fprintf(stderr, "no case has the words \"%s\"\n", only.c_str()); return 2; }
    const GpuInfo g = ProbeGpu(device, runtime);
    if (gate) {   // Setup: the question the first film would ask (ProbeGated), where it is one and has no answer yet
        if (!g.runtime || g.arch.vfg != pm::gpu::kVfgPort || ReadSelfTest(SelfTestKey(g)) >= 0) return 0;
        std::printf("NVIDIA's frame generation is tested on your %s, once: a few seconds, two minutes at most\n", g.name.c_str()); std::fflush(stdout);
        const bool vfg = ProbeGated(device, runtime, [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); }).caps.vfg;
        std::printf("%s\n", vfg ? "it works on this card" : "it does not work on this card: PushMPC makes the added pictures another way");
        return vfg ? 0 : 1;
    }
    if (!quiet) std::printf("GPU: %s (SM %d.%d, %s), driver %d, runtime %s%s\n", g.driver ? g.name.c_str() : "none", g.major, g.minor, g.arch.label, g.driverVersion,
                            g.runtimeDir.c_str(), g.runtime ? "" : " (missing)");
    if (!g.driver) { std::fprintf(stderr, "no NVIDIA GPU: %s\n", g.why.c_str()); return 2; }
    // HUD Lock's kernels against the rule (never part of the RTX 30 gate's cached result)
    // 1 match, 0 mismatch / failure, -1 not in this build (skipped); the counts are printed either way
    bool hudExact = false;
    auto hud = [&]() {
        std::string report;
        const int r = HudSelfTestRun(g, report, hudExact);
        std::printf("%s: %s\n", r > 0 ? "PASS" : r == 0 ? "FAIL" : "SKIP", report.c_str());
        return r;
    };
    if (hudOnly) { const int r = hud(); return r > 0 ? 0 : r == 0 ? 1 : 2; }
    if (!g.runtime) { std::fprintf(stderr, "%s\n", g.runtimeWhy.c_str()); return 2; }
    std::string report;
    bool pass = SelfTestRun(g, ampere, report);
    std::printf("%s: %s\n", pass ? "PASS" : "FAIL", report.c_str());
    if (ampere) { WriteSelfTest(SelfTestKey(g), pass); return pass ? 0 : 1; }
    // each opens and closes an engine of its own in this one process, as a player does film after film
    for (const Case& c : kCases) {
        if (std::string(c.name).find(only) == std::string::npos) continue;
        const char* lacks = c.k >= 2 && !(c.flow ? g.caps.nvof : g.caps.vfg) ? "added pictures" : c.outW && !g.caps.vsr ? "RTX VSR" : c.toHdr && !g.caps.hdr ? "RTX Video HDR" : nullptr;
        const bool right = !lacks && RunCase(g, c, pictures, report);
        std::printf("%s: %s: %s\n", lacks ? "SKIP" : right ? "PASS" : "FAIL", c.name, lacks ? (std::string("no ") + lacks + " here" + (c.k < 2 && !g.caps.netsWhy.empty() ? ": " + g.caps.netsWhy : "")).c_str() : report.c_str()); std::fflush(stdout);
        pass = pass && (lacks || right);
        for (const pm::Light light : { pm::Light::Sdr, pm::Light::Pq, pm::Light::Hlg }) {
            if (lacks || pm::vision::Wide(light) != c.hdrFilm) continue;
            const bool seen = RunSeen(g, c, light, report); pass = pass && seen;
            std::printf("%s: %s%s, Colour vision assist: %s\n", seen ? "PASS" : "FAIL", c.name, light == pm::Light::Hlg ? " as HLG" : "", report.c_str()); std::fflush(stdout);
        }
    }
    // an engine of every stage a player still has when it ends: this program's own end says whether that is a clean one
    if (g.caps.vsr && g.caps.hdr) {
        EngineConfig cfg; cfg.srcW = kCases[0].w; cfg.srcH = kCases[0].h; cfg.plan.vsr = cfg.plan.hdr = true; cfg.plan.vsrQuality = 1; cfg.plan.outW = 2 * cfg.srcW; cfg.plan.outH = 2 * cfg.srcH;
        W().engine = std::make_shared<Engine>(); const bool open = W().engine->Open(g, cfg, report); pass = pass && open;
        std::printf("%s: kept to the program's end%s\n", open ? "OPEN" : "FAIL", open ? ": right where the exit code is" : (": " + report).c_str());
    }
    // the plain run: HUD Lock decides the exit status only where it promises zero mismatches (its exact module ran)
    const int h = hud();
    return pass && (h != 0 || !hudExact) ? 0 : 1;
}
