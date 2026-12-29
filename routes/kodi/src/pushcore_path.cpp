// pushcore_path.cpp: PushMPC's core through pm_pushcore.dll (Windows): the open, the frames, Auto's follow-ups
#include "../../../base/env.h"   // the one environment reader
#include "adapter.h"

namespace pmkodi {

#if defined(_WIN32)
namespace {
constexpr int kAnimeMaxLines = 1080;   // the anime upscalers take pictures up to here
constexpr double kWaitFrames = 2.5, kWaitMinMs = 40.0, kWaitMaxMs = 250.0;   // the wait for a pair: source frames, within these
constexpr double kNoNextMs = 250.0;   // a picture that waits in the core for the next one goes on after this long without one (pushcore_abi.h grainRemoval)
} // namespace

// Windows: pushcore (VFG / DLSS-G on RTX, PushFlow, FSR FG, AMD FRC) through pm_pushcore.dll, first in Auto; it
// decides the multiplier with PushMPC's own Auto rules and settings. The picture keeps the source size (Kodi's DXVA
// renderer upscales, with RTX / Intel Video Super Resolution when switched on in Kodi), unless Auto's anime upscaler
// can run: then pushcore's own upscaler runs to the screen size for the whole stream (Video Super Resolution while
// the picture is not drawn, the anime upscaler while it is: win_anime_route.h), also at x1 (Smoother off or nothing
// to gain) since that is the only place it can run without losing Video Super Resolution. With the bridge's ABI 3
// Auto's drawn treatment (held frames, line art, sign hold, the anime deband preset) follows the measured class too.
// What it cannot take (Kodi 21 HDR tone-mapped to SDR, a shader upscaler chosen, the CPU / GPU engine
// chosen) goes to the engines below.
bool PcPrepare(InputSys* in, const AVStream* st, int bits, double hz, std::string& engWhy)
{
    const AVCodecParameters* p = st->codecpar;
    const int e = Config(in)[ks::kKodi_kodiEngine], up = Config(in)[ks::kKodi_kodiUpscale];
    if (!(e == Value(ks::kKodi_kodiEngine, "Auto") || e == Value(ks::kKodi_kodiEngine, "Core")) || ToneMap(in) || (up != Value(ks::kKodi_kodiUpscale, "Auto") && up != Value(ks::kKodi_kodiUpscale, "Kodi"))) return false;
    // Auto's anime upscaler for this source (pmml's runtime, a model that fits, a picture that is enlarged)
    pmk::WinAnimeIn wi;
    wi.srcW = p->width; wi.srcH = p->height; wi.screenW = ScreenW(in); wi.screenH = ScreenH(in); wi.upscaleSet = up != Value(ks::kKodi_kodiUpscale, "Auto");
    wi.dar = DisplayAspect(st);
    if (up == Value(ks::kKodi_kodiUpscale, "Auto") && ScreenW(in) > 0 && p->height <= kAnimeMaxLines && Enlarged(p, ScreenW(in), ScreenH(in)) && !PmmlRuntime().empty()) {
        const auto pick = pm::PickAnimeSr(pm::policy::OrderOf(pmk::StoredPreset()).policy, unsigned(p->width), unsigned(p->height), unsigned(std::max(ScreenW(in), p->width)), unsigned(std::max(ScreenH(in), p->height)),
                                          PlanFpsOrFilm(in), false, 1.0, nullptr, -1);
        if (pick.model >= 0) wi.autoModel = AnimeModelId(pick.model);
    }
    wi.pushcore = true; wi.pushcoreSr = pmk::PushcoreRoute::BridgeHasAbi3();
    const pmk::WinAnimePlan plan = pmk::PlanWindowsAnime(wi);
    const bool sr = plan.route == pmk::WinUpscale::PushcoreSr;
    if (void* hc = kodi::gui::GetHWContext()) Log(ADDON_LOG_INFO, "Kodi renders on: %s", pmk::AdapterOfContext(hc).c_str());
    pmk::PcConfig c;
    c.width = p->width; c.height = p->height; c.bits = bits > 8 ? 10 : 8;
    int rate = 0, scale = 0;
    StreamFps(st, rate, scale);
    if (rate > 0 && scale > 0) { c.fpsNum = rate; c.fpsDen = scale; }
    const bool uhd = p->width >= kUhdWidth || p->height >= kUhdHeight;
    c.matrix = Matrix(in, p->width >= kHdWidth || p->height >= kHdHeight ? (uhd && bits > 8 ? kBt2020 : kBt709) : kBt601);
    c.transfer = CodePoint(Transfer(in));
    c.primaries = Wide(in, c.matrix) ? kBt2020 : kBt709;
    c.range = OutRange(in);
    c.smoother = Config(in)[ks::kKodi_smoother];   // Auto (PushMPC's Smoother setting), Off, 2..16: pushcore clamps it and reports its k
    c.hudLock = Config(in)[ks::kKodi_hudLock];     // Steady logos: Auto (PushMPC's HudLock setting), On, Off
    c.displayHz = hz;
    c.warp = pm_env("PUSHMPC_KODI_WARP") != nullptr;
    c.showsHdr10 = TakesHdr10<VIDEOCODEC_PICTURE>() && !ToldOrdinary(in);
    c.h264Bits = FileBits(in);
    c.sr = sr; c.outW = plan.outW; c.outH = plan.outH;
    c.animeModel = -1;   // Video Super Resolution until the picture is measured as drawn (AnimeAutoSwitch)
    // Auto's drawn treatment (held frames: the decoder takes a pair's frames late) follows the measured class: off
    // until the picture is measured as drawn (the decoder's PushcoreContentGate); PUSHMPC_KODI_DRAWN=1 on from here
    c.drawn = pmk::KodiDrawnOverride(pm_env("PUSHMPC_KODI_DRAWN")) == 1;
    pmk::PushcoreRoute::SetLog([](const std::string& l) { Log(ADDON_LOG_INFO, "%s", l.c_str()); });
    auto pc = std::make_unique<pmk::PushcoreRoute>();
    std::string why;
    if (!pc->Open(c, why)) {
        if (const std::string lack = pmk::PushcoreRoute::Lack(); !lack.empty()) in->plan.live.Lacks(pm::live::ReadLack(lack));
        engWhy = "pushcore: " + why;
        Log(ADDON_LOG_INFO, "pushcore not used: %s", why.c_str());
        return false;
    }
    if (ToldHdr10(in) && !pc->Hdr()) {   // planned again in the film: the engines below take it back to ordinary pictures in order (HdrLeave), or go on in HDR
        engWhy = "pushcore: it makes no HDR now, and Kodi was told of HDR for this film";
        Log(ADDON_LOG_INFO, "pushcore not used: it makes no HDR now, and Kodi was told of HDR for this film");
        return false;
    }
    std::string upNote;
    if (sr && !pmk::PushcoreAnimeAllowed(pc->Upscales(), pc->SrMethod(), unsigned(p->height))) {
        // pushcore's upscaler is the driver's Video Super Resolution here and the source is DVD size or below: it
        // stays first (the rule every player follows, content_detect.h); the anime model is not armed. Opened only
        // for it (Smoother off): Kodi's own renderer runs the same Video Super Resolution, so pushcore is not needed
        upNote = "; the anime upscaler " + plan.autoModel + " is a candidate: Video Super Resolution stays first at DVD size and below (" +
                 std::to_string(p->height) + " lines)";
        if (!pc->Works()) {
            engWhy = "pushcore: only its upscaler was wanted" + upNote;
            Log(ADDON_LOG_INFO, "pushcore not used:%s", upNote.c_str() + 1);
            return false;
        }
    }
    in->pc.animeModel = sr && upNote.empty() ? plan.autoModel : std::string();
    std::string stepWhy;
    if (sr && upNote.empty() && !pc->AnimeStepOk(stepWhy)) {
        // the user's Auto preset (the MPC filter's rule, decide.h AnimeStepKept): Prefer smoothness keeps the
        // higher frame generation step with the driver's Video Super Resolution; Prefer visuals (the default) arms
        // the anime model as before. Only Auto's own model comes here (Kodi's upscaler pins return above)
        upNote = "; the anime upscaler " + plan.autoModel + " is a candidate: " + stepWhy;
        if (!pc->Works()) {   // cannot be (a step was lost), kept for the same shape
            engWhy = "pushcore: only its upscaler was wanted" + upNote;
            Log(ADDON_LOG_INFO, "pushcore not used:%s", upNote.c_str() + 1);
            return false;
        }
    }
    if (pc->Hdr()) ShowHdr10(in, pc->OutColour(), pc->HdrLight().Peak(), pc->HdrLight().average);
    else ShowAs(in, pc->OutColour());
    in->pc.route = std::move(pc);
    PlanOutput(in, in->pc.route->K(), in->pc.route->OutWidth(), in->pc.route->OutHeight());
    LogVideo(in, p, hz);
    Log(ADDON_LOG_INFO, "engine: pushcore: %s", in->pc.route->Describe().c_str());
    const std::string upWhy = up == Value(ks::kKodi_kodiUpscale, "Kodi") ? std::string("upscaling: Kodi's video scaler (your setting)") : plan.why + upNote;
    Log(ADDON_LOG_INFO, "%s; output %dx%d", upWhy.c_str(), PlanOutW(in), PlanOutH(in));
    Log(ADDON_LOG_INFO, "multiplier: x%d (pushcore, PushMPC's Auto and settings)%s", PlanK(in),
        in->pc.route->Held() ? "; held drawings re-timed by pushcore (its pictures come up to 14 frames later)" : "");
    return true;
}

namespace {
// pushcore's upscaler: Video Super Resolution <-> the anime model, where the user's preset takes it (decide.h AnimeStepKept)
void PcArm(CodecSys* sys)
{
    std::string why;
    AnimeSwitch(sys).Arm(sys->pc.route->Upscales() && sys->pc.route->AnimeStepOk(why) ? sys->in->pc.animeModel : std::string());
}
} // namespace

void PcOpen(CodecSys* sys)
{
    sys->pc.route = std::move(sys->in->pc.route);
    sys->pc.reopened = false;
    if (sys->pc.route) PcArm(sys);
    if (sys->pc.route) sys->pc.gate.SetDrawn(sys->pc.route->Drawn(), pmk::KodiDrawnOverride(pm_env("PUSHMPC_KODI_DRAWN")));
}
pmk::PushcoreRoute* PcRoute(const CodecSys* sys) { return sys->pc.route.get(); }
bool PcOn(const CodecSys* sys) { return sys->pc.route != nullptr; }
void PcLook(CodecSys* sys, double ms) { if (sys->pc.route) sys->pc.route->Look(ms); }
void PcDropWaiting(CodecSys* sys) { sys->pc.pend.clear(); sys->pc.early = -1; }

namespace {
// the wait for a picture that is due: 2.5 source frames, within bounds
double PcWaitMs(const CodecSys* sys) { return std::clamp(kWaitFrames * PaceInterval(sys) / 1000.0, kWaitMinMs, kWaitMaxMs); }
// the anime model gave way for a late film, or is back (the bridge's word, logic/auto/step/playing.h): the switch that follows the measured class waits with it
void PcAnimeWaits(CodecSys* sys)
{
    const bool waits = sys->pc.route->AnimeWaits();
    if (waits == AnimeSwitch(sys).Paused()) return;
    if (waits) AnimeSwitch(sys).Pause(); else AnimeSwitch(sys).Resume();
    Log(waits ? ADDON_LOG_WARNING : ADDON_LOG_INFO, "anime upscaler (Auto): %s; %s", waits ? "it gives way, the film is late: Video Super Resolution from here" : "its own model again", sys->pc.route->Describe().c_str());
}

// one picture on its way out: the one door of this route. pc: pushcore's picture (its ring slice), -1: it did not come and standIn takes its place. A made picture, and
// every one where pushcore hands out the real ones too, was expected from pushcore: the bridge hears of each
void Give(CodecSys* sys, const pmk::Slot& s, int pic, int pc, int standIn)
{
    if (!s.real) sys->pc.route->Count(pc >= 0); else sys->pc.stood += pc < 0;
    if (!s.real || sys->pc.route->AllOut()) sys->pc.route->Came(pc >= 0, s.pts, std::max(PcWaitMs(sys), (pm::MonoS() - sys->pc.from) * 1000.0));   // as long as it may, or as long as we were held
    if (!s.real && pc >= 0) FramesGenerated(sys);
    Queue(sys, Out{s, pic, false, pc >= 0 ? pc : standIn});
}

// what pushcore has finished goes into the pending pictures. newest: the frame last pushed, whose own picture may be there already; wait: for the ones that are due, else only what is there
void RoutePc(CodecSys* sys, bool all, int64_t newest, bool wait)
{
    std::vector<int64_t> want;
    std::vector<int> got;
    std::vector<size_t> idx;
    for (size_t i = 0; i < sys->pc.pend.size(); ++i)
        if (sys->pc.pend[i].pc < 0) { want.push_back(sys->pc.pend[i].s.pts); got.push_back(-1); idx.push_back(i); }
    const double frameUs = PaceInterval(sys);
    const int lag = sys->pc.route->Lag();
    if (newest != AV_NOPTS_VALUE) { want.push_back(newest); got.push_back(-1); }
    if (!want.empty() || !wait) {
        // none comes late: wait for this pair (2.5 source frames); else only what is finished, unless the oldest picture is about to be given up. The film's end:
        // no next picture sends the last ones on, the core does it itself after a while
        const double full = PcWaitMs(sys);
        const size_t due = all ? idx.size() : size_t(std::count_if(idx.begin(), idx.end(), [&](size_t i) { return sys->pc.pend[i].age >= lag; }));   // in their order: the first ones
        const double waitMs = !due || !wait ? 0.0 : all && lag ? kNoNextMs + full : full;
        sys->pc.route->CollectInto(want, int64_t(frameUs / double(std::max(1, PaceK(sys))) / 2.0), waitMs, got, due);
        for (size_t j = 0; j < idx.size(); ++j) if (got[j] >= 0) sys->pc.pend[idx[j]].pc = got[j];
        if (newest != AV_NOPTS_VALUE) sys->pc.early = got.back();
    }
}
// AllOut: route what pushcore has finished, then give out (in order) every picture that is in, or that waited longer than
// pushcore may hold it (the decoded frame of its pair stands in, enlarged if need be)
void DrainPc(CodecSys* sys, bool all, int64_t newest = AV_NOPTS_VALUE)
{
    const int lag = sys->pc.route->Lag();
    RoutePc(sys, all, newest, true);
    for (Pc::Pend& p : sys->pc.pend) ++p.age;
    while (!sys->pc.pend.empty()) {
        const Pc::Pend p = sys->pc.pend.front();
        // pushcore hands its pictures out in order: one still missing while a later one is in will not come
        bool laterIn = sys->pc.early >= 0;
        for (size_t i = 1; i < sys->pc.pend.size() && !laterIn; ++i) laterIn = sys->pc.pend[i].pc >= 0;
        if (p.pc < 0 && !all && p.age <= lag && !laterIn) break;
        sys->pc.pend.pop_front();
        Give(sys, p.s, p.pic, p.pc, p.fallback);
    }
}

// ContentDetect on the decoder's texture, on the GPU (pushcore_route.h MeasureTexture: only the cells and the image
// model's thumbnail come back)
void MeasurePcGpu(CodecSys* sys, void* tex, unsigned slice, int64_t ptsUs, bool disc)
{
    int cls = 0; bool cg = false;
    if (!sys->pc.route->MeasureTexture(tex, slice, ptsUs, disc, cls, cg)) return;
    ContentSet(sys, cls, cg);
    PcContent(sys, cls, cg);
}
} // namespace

namespace {
// the user changed a setting of PushMPC's while the film plays; the bridge has planned again with it, and what the film gave up is back
void PcUserSet(CodecSys* sys)
{
    PcArm(sys);
    if (sys->pc.route->AnimeModel() >= 0 && !AnimeSwitch(sys).Armed()) {   // the new preset does not take the anime model that runs
        int cls = 0; bool cg = false; std::string why;
        ContentClass(sys, cls, cg);
        if (!sys->pc.route->Update(cls, cg, -1, sys->pc.route->Drawn(), why)) Log(ADDON_LOG_WARNING, "pushcore: the anime upscaler keeps running: %s", why.c_str());
    }
    Log(ADDON_LOG_INFO, "a setting changed while the film plays: what it had given up starts over");
}
} // namespace

// pushcore: the decoded frame (its D3D11 texture, or planes uploaded) into pushcore and the ring; then the pictures
// of the previous frame: itself, and the generated frames pushcore delivered for the pair (the real frame where one
// is missing, never a stale picture). A frame pushcore could not take stays in our planes (the CPU copy path).
// Where every picture comes from pushcore (its upscaler, or the drawn treatment) the pictures wait in sys->pc.pend until
// pushcore hands them out (with held-frame re-timing up to Lag() source frames later), then go out in order.
void PcFrame(CodecSys* sys, AVFrame* frame, AVFrame* sw)
{
    sys->pc.from = pm::MonoS();
    AVFrame* f = frame;
    const int64_t pts = FramePts(sys, f);
    // the CPU planes at the frame's size (a frame pushcore cannot take falls back to them); a new size: no pair across it
    const int bits = sys->pc.route->TenBit() ? 10 : 8;
    IoFit(sys, f->width, f->height, bits);
    const bool contiguous = PaceFollows(sys, pts);
    const int cur = NextSlot(sys);
    std::string err;
    int k = 1;
    if (const char* what = FilmBroke(sys)) sys->pc.route->Broke(what);
    if (sys->pc.route->Pair(pts, contiguous, k, err))   // a new graph took over between two pictures: none was dropped
        Log(ADDON_LOG_INFO, "pushcore: runs from here: %s", sys->pc.route->Describe().c_str());
    if (sys->pc.route->UserChanged()) PcUserSet(sys);
    PcAnimeWaits(sys);
    PaceSet(sys, k);
    if (!err.empty()) { WarnOnce(sys, "pushcore: %s", err); err.clear(); }
    int slot = -1;
    bool planes = false;
    // pushcore is busy: what it has finished goes to the pictures that wait for it, for as long as one that is due may take
    const auto fetch = [&, until = pm::MonoS() + PcWaitMs(sys) / 1000] {
        RoutePc(sys, false, sys->pc.prevOut && sys->pc.early < 0 ? Prev(sys).pts : AV_NOPTS_VALUE, false);
        return pm::MonoS() < until;
    };
    if (f->format == AV_PIX_FMT_D3D11 && f->hw_frames_ctx) {
        void* tex = f->data[0];
        const unsigned slice = unsigned(reinterpret_cast<intptr_t>(f->data[1]));
        if (!Narrowed(sys->in)) slot = sys->pc.route->PushTexture(tex, slice, pts, contiguous, err, fetch);
        if (slot >= 0) MeasurePcGpu(sys, tex, slice, pts, !contiguous);
        else {   // keep it on the CPU
            f = ToCpu(f, sw);
            if (!f) { av_frame_unref(frame); return; }   // no picture at all: drop it
        }
    }
    if (slot < 0 && !f->hw_frames_ctx) {
        PicsIn(sys, f, cur);
        planes = true;
        if (err.empty()) slot = sys->pc.route->PushPlanes(Pic(sys, cur).Yuv(), pts, contiguous, err, fetch);
    }
    av_frame_unref(frame);
    av_frame_unref(sw);
    if (planes) ContentMeasure(sys, Pic(sys, cur), pts, !contiguous);   // the class itself goes to OnContentPc
    if (!err.empty()) {   // being busy is no error, and does not take the one line of a real one
        if (!sys->pc.route->Full()) WarnOnce(sys, "pushcore: %s", err);
        else if (!std::exchange(sys->pc.busySaid, true)) Log(ADDON_LOG_INFO, "pushcore: %s: the film's own picture goes out in its place", err.c_str());
    }
    if (Prev(sys).have) {
        const bool pair = slot >= 0 && sys->pc.prev >= 0;
        const std::vector<pmk::Slot> slots = pmk::SlotsForPair(Prev(sys).pts, pts, PaceK(sys), contiguous, pair);
        if (sys->pc.route->AllOut()) {
            for (const pmk::Slot& s : slots) sys->pc.pend.push_back(Pc::Pend{s, Prev(sys).slot, sys->pc.prev, !s.real ? -1 : sys->pc.prevOut ? std::exchange(sys->pc.early, -1) : sys->pc.prev});
        } else {
            std::vector<int64_t> want;
            for (const pmk::Slot& s : slots) if (!s.real) want.push_back(s.pts);
            std::vector<int> got;
            if (!want.empty()) sys->pc.route->Collect(want, double(pts - Prev(sys).pts), got);
            size_t j = 0;
            for (const pmk::Slot& s : slots) Give(sys, s, Prev(sys).slot, s.real ? sys->pc.prev : got[j++], sys->pc.prev);
        }
    }
    if (sys->pc.route->AllOut()) DrainPc(sys, false, slot >= 0 ? pts : AV_NOPTS_VALUE);
    sys->pc.prev = slot; sys->pc.prevOut = sys->pc.route->AllOut();
    PrevSet(sys, cur, pts);
}

void PcLast(CodecSys* sys)
{
    sys->pc.from = pm::MonoS();
    const pmk::Slot last{Prev(sys).pts, 0.f, true, true};
    if (sys->pc.route->AllOut()) { sys->pc.pend.push_back(Pc::Pend{last, Prev(sys).slot, sys->pc.prev, std::exchange(sys->pc.early, -1)}); DrainPc(sys, true); }
    else Queue(sys, Out{last, Prev(sys).slot, true, sys->pc.prev});
}

// the measured class on the pushcore route: Auto's anime upscaler (AnimeAutoSwitch, at most once per 30 s) and the
// drawn treatment (the class itself, at most once per 10 s), both through the bridge's settings update (beside the
// running graph: pictures go on, PcFrame says when it took over)
void PcContent(CodecSys* sys, int cls, bool cg)
{
    if (!sys->pc.route) return;
    const double now = pm::MonoS();
    std::string running;
    if (sys->pc.route->AnimeModel() >= 0) running = AnimeModelId(sys->pc.route->AnimeModel());
    pmk::PushcoreContentGate::Ask a = sys->pc.gate.Update(cls, cg, now, AnimeSwitch(sys), sys->pc.route->Upscales(), running);
    if (!a.update) return;
    std::string why;
    if (a.switched && !a.model.empty() && sys->pc.route->AnimeModel() < 0 && !sys->pc.reopened && sys->pc.route->CanReopenDrawn()) {
        // P431: the first switch-on goes through the bridge's one reopen at the drawn verdict, so the anime upscaler
        // runs at the frame generation step the user's Auto preset budgets for it (lower-only), not at the open's step
        // (budgeted for Video Super Resolution), which an update would keep. Later switches stay on the update.
        sys->pc.reopened = true;
        const int kWas = PaceK(sys);
        const int r = sys->pc.route->ReopenDrawn(cls, cg, a.drawn, why);
        if (r == 0) {
            PaceSet(sys, sys->pc.route->K());   // as SwapEngine: the multiplier follows the engine mid-stream
            sys->pc.gate.Done(a, true, now, AnimeSwitch(sys));
            std::string bridgeModel;
            if (sys->pc.route->AnimeModel() >= 0) bridgeModel = AnimeModelId(sys->pc.route->AnimeModel());
            Log(ADDON_LOG_INFO, "anime upscaler (Auto) on at the drawn verdict (measured %s%s): pushcore reopened once, x%d -> x%d, model %s%s (%s); %s",
                pushmpc::content::ClassName(cls), cg ? ", rendered 3D CG" : "", kWas, PaceK(sys), bridgeModel.empty() ? "none" : bridgeModel.c_str(),
                bridgeModel == a.model ? "" : (" in place of " + a.model).c_str(), why.c_str(), sys->pc.route->Describe().c_str());
            if (a.drawnChanged)
                Log(ADDON_LOG_INFO, "pushcore: held drawings %s", sys->pc.route->Held() ? "re-timed from here (pictures up to 14 frames later)" : "not re-timed");
            return;
        }
        // not reopened: the open's settings keep running at the open's step; Auto's anime upscaler stays off for
        // this stream (1: Auto runs none here, e.g. Prefer smoothness keeps Video Super Resolution; < 0: refused or
        // rolled back). The rest of the verdict (the class, the drawn treatment) still goes through the update.
        AnimeSwitch(sys).Disarm();
        Log(r == 1 ? ADDON_LOG_INFO : ADDON_LOG_WARNING, "anime upscaler (Auto): not turned on at the drawn verdict (%s %d: %s); x%d keeps running%s",
            r == 1 ? "kept" : "reopen failed,", r, why.c_str(), PaceK(sys), r == -2 ? "; pushcore did not come back with the open's settings" : "");
        if (r <= -2) return;   // pushcore's state is not the open's: no update on top of it
        a.switched = false; a.model = running;
    }
    const int model = a.model.empty() ? -1 : pm::AnimeSrModelIndex(std::wstring(a.model.begin(), a.model.end()));
    const bool ok = sys->pc.route->Update(cls, cg, model, a.drawn, why);
    sys->pc.gate.Done(a, ok, now, AnimeSwitch(sys));
    if (ok && a.drawnChanged)
        Log(ADDON_LOG_INFO, "pushcore: held drawings %s (measured %s)%s", sys->pc.route->Held() ? "re-timed from here (pictures up to 14 frames later)" : "no longer re-timed",
            pushmpc::content::ClassName(cls), sys->pc.route->Held() ? "" : "; every picture stays pushcore's");
    if (ok) Log(ADDON_LOG_INFO, "pushcore: content %s%s -> %s", pushmpc::content::ClassName(cls), cg ? " (rendered 3D CG)" : "", sys->pc.route->Describe().c_str());
    else Log(ADDON_LOG_WARNING, "pushcore: content %s%s not applied: %s", pushmpc::content::ClassName(cls), cg ? " (rendered 3D CG)" : "", why.c_str());
}

void PcFlush(CodecSys* sys)
{
    if (sys->pc.route) sys->pc.route->Flush();
    PcDropWaiting(sys);
}
void PcClose(CodecSys* sys)
{
    if (sys->pc.route) Log(ADDON_LOG_INFO, "pushcore: %llu generated frames delivered, %llu missing (the real frame shown), %llu of its real ones, %llu waits ran out",
                  static_cast<unsigned long long>(sys->pc.route->Delivered()), static_cast<unsigned long long>(sys->pc.route->Missed()), static_cast<unsigned long long>(sys->pc.stood), static_cast<unsigned long long>(sys->pc.route->RanOut()));
}
#endif

} // namespace pmkodi
