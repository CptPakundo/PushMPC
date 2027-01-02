// SPDX-License-Identifier: GPL-3.0-or-later
// What the portable GPU engine does to each finished picture last, whatever made it and wherever it goes from there: an ordinary film shown in HDR (Config::hdr), by PushMP's own curve, and Colour
// vision assist (Config::seen), alone or behind the curve, in one pass. The steps before it draw the picture in the film's own depth in a buffer on the card (Drawn); this one makes of it what the
// host gets (Leaves). The curve and its numbers: engine/shaders/sdr_curve.hlsli and logic/hdr/sdr_curve.h, as in the Windows core; the assist's: colour_vision.hlsli and
// logic/picture/colour_vision.h; the shaders: engine/shaders/sdr_curve_yuv.hlsl, seen_apart_yuv.hlsl, sdr_sums_yuv.hlsl.
#include "engines/gpu/gpu_engine_impl.h"
#include <array>
#include "gpu_shown.h"
#include "hlsl_spv.h"   // spv/: made by hlsl_spv.cmake

namespace pmvs::gpu {

namespace {
enum SumsSlot : uint32_t { kSumsY, kSumsU, kSumsV, kSumsAt };   // the bindings as the shaders have them
enum CurveSlot : uint32_t { kCurveFilm, kCurveShown, kCurveHalves };
constexpr int kTen = 10, kWord = 4, kHalf = 8, kWhole = 16;  // the depth HDR leaves in; bytes the shader reads at once, and stores
constexpr int kThreads = 8, kGroupH = 16, kSumGroup = 64;    // a group's threads in a row, each of which stores 16 bytes; rows and pixels a group covers (the shaders')
constexpr VkDeviceSize kRecord = 256, kSumBytes = 4 * sizeof(uint32_t);   // the sums of a picture: any device's offset alignment
CurveNumbers NumbersOf(const pm::YuvColour& film, int bits, const pm::hdr::SdrCurve::Numbers& last)
{
    const pm::ChromaShare s = pm::ChromaShareOf(film.matrix); const pm::YuvCodes n = pm::CodesOf(film.range, bits);
    return { { float(s.rv), float(s.gu), float(s.gv), float(s.bu) }, { n.black, 1 / n.luma, n.mid, 1 / n.chroma }, last };
}
CurveNumbers NumbersOf(const ShowHdr& h, int bits, float gain) { return NumbersOf(h.film, bits, h.curve.For(gain)); }
CurveNumbers NumbersOf(const ShowSeen& s, int bits)   // no curve: in its place what seen_apart_yuv.hlsl has there
{
    const pm::ChromaShare c = pm::ChromaShareOf(s.film.matrix); const pm::YuvCodes n = pm::CodesOf(s.film.range, bits); const auto low = [](double v) { return float(v - double(float(v))); };
    return NumbersOf(s.film, bits, { { n.most, low(c.rv), low(c.gu), low(c.gv) }, { low(c.bu), n.luma, n.chroma } });
}
const char* const kAssist = pm::settings::kTable[pm::settings::kRow_colourVision].key;
bool Limits(const pm::hdr::SdrCurve& c) { return c.average > 0 && c.gain > 0; }
}  // namespace

HlslShader LastOf(const Config& c)
{
    if (c.hdr) return c.seen ? HlslShader{ kSpv_SdrCurveSeenYuv, "CS_SdrCurveYuv" } : HlslShader{ kSpv_SdrCurveYuv, "CS_SdrCurveYuv" };
    return !c.seen ? HlslShader{} : c.bits > 8 ? HlslShader{ kSpv_SeenYuv16, "CS_SeenApartYuv" } : HlslShader{ kSpv_SeenYuv8, "CS_SeenApartYuv" };
}
HlslShader SdrSumsYuv() { return { kSpv_SdrSumsYuv, "CS_SdrSumsYuv" }; }

struct Engine::Impl::ShownStage {
    static constexpr uint64_t kSums = 64;   // records of film pictures that are not shown yet: more than are ever between a picture's coming and its showing; behind them the trial's
    struct Sum { uint64_t serial, done, at; double seconds; bool scene; };   // whose (Slot::serial), the ticket of the job that takes it, its record, that picture's time; scene: another one begins with it
    Buffer flat, sums; std::deque<Sum> due; uint64_t written = 0, scenes = 0; double seconds = 0; bool fresh = false;   // fresh: the next picture does not follow the last one
    pm::hdr::CurveLimiter limiter;
};

bool Engine::Impl::ShownOpen(std::string& err)
{
    if (!Last()) return true;
    leaves = SheetOf(cfg.hdr ? kTen : cfg.bits, cfg.semiPlanarOut, cfg.msbOut, kWhole); drawn = SheetOf(cfg.bits, false, false);
    last = std::make_shared<ShownStage>();
    if (leaves.stride > ctx->Limits().maxStorageBufferRange) { err = "a picture of " + std::to_string(leaves.stride) + " bytes is more than a shader reaches here"; return false; }
    return ctx->CreateBuffer(drawn.stride, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, last->flat, err)
        && (!cfg.hdr || ctx->CreateBuffer((ShownStage::kSums + 1) * kRecord, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, last->sums, err));
}
void Engine::Impl::ShownFree() { if (last) { ctx->Destroy(last->flat); ctx->Destroy(last->sums); } last.reset(); }
void Engine::Impl::ShownLost(const std::string& why)
{
    const std::string said = " left out: it could not be set up on this card (" + why + ")";
    if (cfg.hdr) lighting = { "SDR to HDR" + said, { "", "failed" } };
    if (cfg.seen) seeing = { "Colour vision assist" + said, { kAssist, "failed" } };
    ShownFree(); cfg.hdr.reset(); cfg.seen.reset(); drawn = leaves = SheetOf(cfg.bits, cfg.semiPlanarOut, cfg.msbOut);
}
Engine::Impl::Place Engine::Impl::Drawn(int out) const { return last ? Place{ &last->flat, 0, drawn.stride } : Leaves(out); }

// The limiter goes by the film's pictures and never by the clock: the sums of each are taken where it comes in, and read when that very picture is shown, or one made behind it. So a cut's first picture has its own light,
// and the made ones behind a picture have that one's. The job that takes them is long done by then, but where the picture goes out at once (x1): then this waits for the picture's own upload,
// and with it for the signal of a host that handed one in (SubmitEx): to be measured before an mpv host switches HDR on
bool Engine::Impl::CurveSums(Job& j, const Slot& s, std::string& err)
{
    if (!last || !cfg.hdr || !Limits(cfg.hdr->curve)) return true;
    ShownStage& g = *last; uint64_t at = ShownStage::kSums;   // a trial's: timed, never read
    if (!trial) {
        if (g.due.size() == ShownStage::kSums) { if (const uint64_t oldest = g.due.front().serial; !CurveTo(oldest, err)) return false; }   // of a host that shows nothing for so long: its light goes on all the same
        constexpr double kOne = 1e7; at = g.written++ % ShownStage::kSums;
        g.seconds = s.at != pm::grain::kNoTime ? double(s.at) / kOne : g.seconds + 1 / pm::kFilmFps;   // nobody told its time: a film's pace
        g.due.push_back({ s.serial, value + 1, at, g.seconds, std::exchange(g.fresh, false) });        // the job is handed on next
    }
    vkCmdFillBuffer(j.cb, g.sums.buf, at * kRecord, kRecord, 0); Barrier(j.cb);
    const SumsConsts k{ uint32_t(cfg.width), uint32_t(cfg.height), kRaw, cfg.hdr->wide, NumbersOf(*cfg.hdr, cfg.bits, cfg.hdr->curve.gain) };
    return Bind(*this, j, PSdrSums).Img(kSumsY, s.y.view).Img(kSumsU, s.u.view).Img(kSumsV, s.v.view).Buf(kSumsAt, g.sums, at * kRecord, kSumBytes).Run(&k, Groups(cfg.width, kSumGroup), Groups(cfg.height, kSumGroup), err);
}
bool Engine::Impl::CurveTo(uint64_t serial, std::string& err)
{
    for (auto& due = last->due; !due.empty() && due.front().serial <= serial; due.pop_front()) {
        const ShownStage::Sum& of = due.front(); uint32_t s[4]; if (!WaitValue(of.done, err)) return false;
        std::memcpy(s, static_cast<const uint8_t*>(last->sums.map) + of.at * kRecord, sizeof s); last->limiter.Take(s, of.seconds, last->scenes += of.scene, cfg.hdr->curve);
    }
    return true;
}
void Engine::Impl::CurveScene(uint64_t serial) { if (last) for (auto& of : last->due) of.scene |= of.serial == serial; }
void Engine::Impl::CurveAnew() { if (last) last->fresh = true; }

bool Engine::Impl::Show(Job*& j, int slot, int out, std::string& err)
{
    if (!last) return true;
    if (!trial && !CurveTo(slots[size_t(slot)].serial, err)) return false;
    if (!Submit(*j, err)) return false;
    bool ok = true; j = &Begin(err, ok, Job::kCurve); if (!ok) return false;   // a job of its own: its time is no part of a made picture's. Behind a barrier for all before it
    const auto in = [](uint64_t bytes) { return uint32_t(bytes / kWord); }; const auto to = [](uint64_t bytes, int by) { return uint32_t(bytes / uint64_t(by)); }; const int by = leaves.one ? kWhole : kHalf; constexpr int kWide = 2;   // flags, bit 1
    const CurveConsts k{ uint32_t(outW), uint32_t(outH), uint32_t(drawn.bps), uint32_t(leaves.Flags() | (cfg.hdr && cfg.hdr->wide ? kWide : 0)), { in(drawn.pitchY), in(drawn.pitchC), in(drawn.offU), in(drawn.offV) },
                         { to(leaves.pitchY, kWhole), to(leaves.pitchC, by), to(leaves.offU, by), to(leaves.offV, by) }, cfg.hdr ? NumbersOf(*cfg.hdr, cfg.bits, last->limiter.Gain(cfg.hdr->curve)) : NumbersOf(*cfg.seen, cfg.bits) };
    return Bind(*this, *j, PShown).Buf(kCurveFilm, Drawn(out)).Buf(kCurveShown, Leaves(out)).Buf(kCurveHalves, Leaves(out)).Run(&k, Groups(outW, kThreads * kWhole / leaves.bps), Groups(outH, kGroupH), err);
}

bool Engine::Changes(int slot) const { return m->cfg.upscaler != Upscaler::None || m->last || Cleaned(slot) || (m->back && !m->grain); }   // back alone: its grain went before it came
const Lighting& Engine::Light() const { return m->lighting; }
const Lighting& Engine::Seen() const { return m->seeing; }
int Engine::OutBits() const { return m->leaves.bits; }
float Engine::CurveGain() const { return m->last && m->cfg.hdr ? m->last->limiter.Gain(m->cfg.hdr->curve) : 0; }

}  // namespace pmvs::gpu
