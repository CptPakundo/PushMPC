// SPDX-License-Identifier: GPL-3.0-or-later
// An ordinary film shown in HDR by the portable GPU engine (Config::hdr): PushMP's own curve as the last step of each finished picture, whatever made it and wherever it goes from there.
// The steps before it draw the picture in the film's own depth in a buffer on the card (Drawn); this one turns it into HDR10 where the host gets it (Leaves). The curve and its
// numbers: engine/shaders/sdr_curve.hlsli and logic/hdr/sdr_curve.h, as in the Windows core; the shaders: engine/shaders/sdr_curve_yuv.hlsl, sdr_sums_yuv.hlsl.
#include "engines/gpu/gpu_engine_impl.h"
#include <array>
#include "gpu_curve.h"
#include "hlsl_spv.h"   // spv/: made by hlsl_spv.cmake

namespace pmvs::gpu {

namespace {
enum SumsSlot : uint32_t { kSumsY, kSumsU, kSumsV, kSumsAt };   // the bindings as the shaders have them
enum CurveSlot : uint32_t { kCurveFilm, kCurveShown, kCurveHalves };
constexpr int kTen = 10, kWord = 4, kHalf = 8, kWhole = 16;  // the depth that leaves; bytes the shader reads at once, and stores
constexpr int kGroupW = 64, kGroupH = 16, kSumGroup = 64;    // pixels a group covers (the shaders')
constexpr VkDeviceSize kRecord = 256, kSumBytes = 4 * sizeof(uint32_t);   // the sums of a picture: any device's offset alignment
CurveNumbers NumbersOf(const ShowHdr& h, int bits, float gain)
{
    const pm::ChromaShare s = pm::ChromaShareOf(h.film.matrix); const pm::YuvCodes n = pm::CodesOf(h.film.range, bits);
    return { { float(s.rv), float(s.gu), float(s.gv), float(s.bu) }, { n.black, 1 / n.luma, n.mid, 1 / n.chroma }, h.curve.For(gain) };
}
bool Limits(const pm::hdr::SdrCurve& c) { return c.average > 0 && c.gain > 0; }
}  // namespace

HlslShader SdrCurveYuv() { return { kSpv_SdrCurveYuv, "CS_SdrCurveYuv" }; }
HlslShader SdrSumsYuv() { return { kSpv_SdrSumsYuv, "CS_SdrSumsYuv" }; }

struct Engine::Impl::CurveStage {
    static constexpr uint64_t kSums = 64;   // records of film pictures that are not shown yet: more than are ever between a picture's coming and its showing; behind them the trial's
    struct Sum { uint64_t serial, done, at; double seconds; bool scene; };   // whose (Slot::serial), the ticket of the job that takes it, its record, that picture's time; scene: another one begins with it
    Buffer flat, sums; std::deque<Sum> due; uint64_t written = 0, scenes = 0; double seconds = 0; bool fresh = false;   // fresh: the next picture does not follow the last one
    pm::hdr::CurveLimiter limiter;
};

bool Engine::Impl::CurveOpen(std::string& err)
{
    if (!cfg.hdr) return true;
    leaves = SheetOf(kTen, cfg.semiPlanarOut, cfg.msbOut, kWhole); drawn = SheetOf(cfg.bits, false, false);
    curve = std::make_shared<CurveStage>();
    if (leaves.stride > ctx->Limits().maxStorageBufferRange) { err = "a picture of " + std::to_string(leaves.stride) + " bytes is more than a shader reaches here"; return false; }
    return ctx->CreateBuffer(drawn.stride, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, curve->flat, err)
        && ctx->CreateBuffer((CurveStage::kSums + 1) * kRecord, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, curve->sums, err);
}
void Engine::Impl::CurveFree() { if (curve) { ctx->Destroy(curve->flat); ctx->Destroy(curve->sums); } curve.reset(); }
void Engine::Impl::CurveLost(const std::string& why)
{
    CurveFree(); cfg.hdr.reset(); drawn = leaves = SheetOf(cfg.bits, cfg.semiPlanarOut, cfg.msbOut);
    lighting = { "SDR to HDR left out: it could not be set up on this card (" + why + ")", { "", "failed" } };
}
Engine::Impl::Place Engine::Impl::Drawn(int out) const { return curve ? Place{ &curve->flat, 0, drawn.stride } : Leaves(out); }

// The limiter goes by the film's pictures and never by the clock: the sums of each are taken where it comes in, and read when that very picture is shown, or one made behind it. So a cut's first picture has its own light,
// and the made ones behind a picture have that one's. The job that takes them is long done by then, but where the picture goes out at once (x1): then this waits for the picture's own upload,
// and with it for the signal of a host that handed one in (SubmitEx): to be measured before an mpv host switches HDR on
bool Engine::Impl::CurveSums(Job& j, const Slot& s, std::string& err)
{
    if (!curve || !Limits(cfg.hdr->curve)) return true;
    CurveStage& g = *curve; uint64_t at = CurveStage::kSums;   // a trial's: timed, never read
    if (!trial) {
        if (g.due.size() == CurveStage::kSums) { if (const uint64_t oldest = g.due.front().serial; !CurveTo(oldest, err)) return false; }   // of a host that shows nothing for so long: its light goes on all the same
        constexpr double kOne = 1e7; at = g.written++ % CurveStage::kSums;
        g.seconds = s.at != pm::grain::kNoTime ? double(s.at) / kOne : g.seconds + 1 / pm::kFilmFps;   // nobody told its time: a film's pace
        g.due.push_back({ s.serial, value + 1, at, g.seconds, std::exchange(g.fresh, false) });        // the job is handed on next
    }
    vkCmdFillBuffer(j.cb, g.sums.buf, at * kRecord, kRecord, 0); Barrier(j.cb);
    const SumsConsts k{ uint32_t(cfg.width), uint32_t(cfg.height), kRaw, cfg.hdr->wide, NumbersOf(*cfg.hdr, cfg.bits, cfg.hdr->curve.gain) };
    return Bind(*this, j, PSdrSums).Img(kSumsY, s.y.view).Img(kSumsU, s.u.view).Img(kSumsV, s.v.view).Buf(kSumsAt, g.sums, at * kRecord, kSumBytes).Run(&k, Groups(cfg.width, kSumGroup), Groups(cfg.height, kSumGroup), err);
}
bool Engine::Impl::CurveTo(uint64_t serial, std::string& err)
{
    for (auto& due = curve->due; !due.empty() && due.front().serial <= serial; due.pop_front()) {
        const CurveStage::Sum& of = due.front(); uint32_t s[4]; if (!WaitValue(of.done, err)) return false;
        std::memcpy(s, static_cast<const uint8_t*>(curve->sums.map) + of.at * kRecord, sizeof s); curve->limiter.Take(s, of.seconds, curve->scenes += of.scene, cfg.hdr->curve);
    }
    return true;
}
void Engine::Impl::CurveScene(uint64_t serial) { if (curve) for (auto& of : curve->due) of.scene |= of.serial == serial; }
void Engine::Impl::CurveAnew() { if (curve) curve->fresh = true; }

bool Engine::Impl::Curve(Job*& j, int slot, int out, std::string& err)
{
    if (!curve) return true;
    if (!trial && !CurveTo(slots[size_t(slot)].serial, err)) return false;
    if (!Submit(*j, err)) return false;
    bool ok = true; j = &Begin(err, ok, Job::kCurve); if (!ok) return false;   // a job of its own: its time is no part of a made picture's. Behind a barrier for all before it
    const auto in = [](uint64_t bytes) { return uint32_t(bytes / kWord); }; const auto to = [](uint64_t bytes, int by) { return uint32_t(bytes / uint64_t(by)); }; const int by = leaves.one ? kWhole : kHalf; constexpr int kWide = 2;   // flags, bit 1
    const CurveConsts k{ uint32_t(outW), uint32_t(outH), uint32_t(drawn.bps), uint32_t(leaves.Flags() | (cfg.hdr->wide ? kWide : 0)), { in(drawn.pitchY), in(drawn.pitchC), in(drawn.offU), in(drawn.offV) },
                         { to(leaves.pitchY, kWhole), to(leaves.pitchC, by), to(leaves.offU, by), to(leaves.offV, by) }, NumbersOf(*cfg.hdr, cfg.bits, curve->limiter.Gain(cfg.hdr->curve)) };
    return Bind(*this, *j, PSdrCurve).Buf(kCurveFilm, Drawn(out)).Buf(kCurveShown, Leaves(out)).Buf(kCurveHalves, Leaves(out)).Run(&k, Groups(outW, kGroupW), Groups(outH, kGroupH), err);
}

bool Engine::Changes(int slot) const { return m->cfg.upscaler != Upscaler::None || m->curve || Cleaned(slot) || (m->back && !m->grain); }   // back alone: its grain went before it came
const Lighting& Engine::Light() const { return m->lighting; }
int Engine::OutBits() const { return m->leaves.bits; }
float Engine::CurveGain() const { return m->curve ? m->curve->limiter.Gain(m->cfg.hdr->curve) : 0; }

}  // namespace pmvs::gpu
