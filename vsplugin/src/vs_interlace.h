// Interlaced input on the VapourSynth routes (pushmpc.Enhance, pushmpc.Interlace for the script's rife preset): measured
// in the picture as the DirectShow filter and the Kodi add-on measure it (content_detect.h CombMeter: field combing on
// moving areas of the native luma, 24 moving frames, half or more combed = interlaced), never from names. The frames'
// _FieldBased (mpv's vf_vapoursynth and the source filters set it) is a prior: it is logged and sizes the look, as the
// stream's field_order does in Kodi, but the picture decides. Interlaced: PushMPC steps aside, the clip passes through
// unchanged at the source rate (frame generation and upscaling on combed pictures would smear the combs).
//
// A VapourSynth filter fixes its length and rate when it is created, so the decision is made there:
//   - a clip of known length (vspipe, an encode script): the first frames are read at once (kProbeFlagged of them
//     when frame 0 says progressive, else kProbe; the Kodi add-on's look) and decide, the field combing and the 2:3
//     pulldown cadence together (interlace_verdict.h InterlaceMeter, telecine first, as on the other routes):
//     interlaced or telecine, the output is the clip itself, N of N frames. Telecine steps aside as the routes that
//     decide once at the start do (the DirectShow filter, the Kodi add-on): VapourSynth's core has no field matcher
//     (mpv's route puts FFmpeg's fieldmatch + decimate in front through pushmpc.lua; pushmpc.vpy has no IVTC), so the
//     film is left as it is instead of frames being generated from its combed pictures; a script that inverse-
//     telecines first (VIVTC's VFM + VDecimate) gives the plugin whole 24p frames, which it then generates from;
//   - mpv's source of unknown length (no frame exists while the script loads): the guard that already sits on that
//     source (eof_guard.h) measures the first frames as they pass (kGiveUp frames without enough motion count as
//     progressive, the filter's rule). The verdict is kept for the stream in the process (vs_content.h's memo) and,
//     when it differs from what the running instance was created as, the status file asks pushmpc.lua to add the
//     filter again (interlace_reload=1), as for a measured rate; the next instance starts as the verdict says. Every
//     instance measures again, so a progressive stream after an interlaced one of the same size and rate gets its
//     frame generation back the same way.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include "VapourSynth4.h"
#include "pushmpc/content_detect.h"
#include "pushmpc/cadence_detect.h"
#include "pushmpc/interlace_verdict.h"
#include "eof_guard.h"
#include "vs_content.h"
#include "vslog.h"

namespace pmvs {

using pushmpc::content::CombMeter;
using pushmpc::content::InterlaceMeter;

inline int64_t IlArgInt(const VSMap* in, const VSAPI* a, const char* key, int64_t def)
{
    int err = 0;
    const int64_t v = a->mapGetInt(in, key, 0, &err);
    return err ? def : v;
}
// one frame's luma into a meter (CombMeter, CadenceMeter: YUV or Gray, integer samples)
template <class Meter>
inline auto PushLuma(Meter& m, const VSAPI* a, const VSFrame* f)
{
    const VSVideoFormat* vf = a->getVideoFrameFormat(f);
    if (!vf || vf->sampleType != stInteger || (vf->colorFamily != cfYUV && vf->colorFamily != cfGray)) return m.verdict();
    const int w = a->getFrameWidth(f, 0), h = a->getFrameHeight(f, 0);
    if (vf->bytesPerSample == 1) return m.Push(a->getReadPtr(f, 0), a->getStride(f, 0), w, h, 0);
    return m.Push(reinterpret_cast<const uint16_t*>(a->getReadPtr(f, 0)), a->getStride(f, 0) / 2, w, h, std::max(0, vf->bitsPerSample - 8));
}
// the same with the frame's interlace flag (CombMeter, InterlaceMeter: +1 interlaced, 0 progressive, -1 unknown)
template <class Meter>
inline auto PushLuma(Meter& m, const VSAPI* a, const VSFrame* f, int flag)
{
    const VSVideoFormat* vf = a->getVideoFrameFormat(f);
    if (!vf || vf->sampleType != stInteger || (vf->colorFamily != cfYUV && vf->colorFamily != cfGray)) return m.verdict();
    const int w = a->getFrameWidth(f, 0), h = a->getFrameHeight(f, 0);
    if (vf->bytesPerSample == 1) return m.Push(a->getReadPtr(f, 0), a->getStride(f, 0), w, h, 0, flag);
    return m.Push(reinterpret_cast<const uint16_t*>(a->getReadPtr(f, 0)), a->getStride(f, 0) / 2, w, h, std::max(0, vf->bitsPerSample - 8), flag);
}
// _FieldBased as the meters' flag: 0 -> 0 (progressive), 1 / 2 -> +1 (interlaced), not set -> -1 (unknown)
inline int IlFlag(int fieldBased) { return fieldBased < 0 ? -1 : fieldBased == 0 ? 0 : 1; }
// the give-up's reason: line-doubled frames left unjudged for want of a flag, or a still stretch
inline const char* GiveUpWhy(const CombMeter& c)
{
    return c.skippedDoubled() >= CombMeter::kNeed ? " (doubled-ambiguous: line-doubled frames with no field order and no flag, treated as progressive)"
                                                  : " (too little motion to tell: treated as progressive)";
}
// _FieldBased: 0 progressive, 1 bottom field first, 2 top field first; -1 not set
inline int FieldBased(const VSAPI* a, const VSFrame* f)
{
    int e = 0;
    const int64_t v = a->mapGetInt(a->getFramePropertiesRO(f), "_FieldBased", 0, &e);
    return e ? -1 : int(v);
}
// the field order the meter judged ("" when not known, e.g. a verdict remembered from an earlier instance)
inline std::string OrderWhy(int top, int bottom, int judged)
{
    return judged < 0 ? std::string() : std::format("; field order: top first on {}, bottom first on {} of {} judged frames", top, bottom, judged);
}
inline std::string IlWhy(int combed, int measured, int top = 0, int bottom = 0, int judged = -1)
{
    return std::format("interlaced input (field combing measured on {} of {} moving frames{})", combed, measured, OrderWhy(top, bottom, judged));
}
inline std::string ProgressiveWhy(const CombMeter& c, CombMeter::Verdict v, int flagged, int seen)
{
    return std::format("progressive (measured): {} of {} moving frames combed (field order: top first on {}, bottom first on {} of {} judged frames){}; flags said {} of {} frames interlaced",
                       c.combed(), c.measured(), c.topFirst(), c.bottomFirst(), c.parityMeasured(),
                       v == CombMeter::kMeasuring ? GiveUpWhy(c) : "", flagged, seen);
}
inline void RememberInterlace(const std::string& key, int il, int measured, int combed)
{
    std::lock_guard<std::mutex> lk(MemoLock());
    StreamMemo& m = Memo()[key];
    m.il = il; m.ilMeasured = measured; m.ilCombed = combed;
}

// the measurement while mpv plays (in the source's guard): thread-safe, decides once. Two measures on the same frames:
// the field combing (CombMeter) and the 2:3 pulldown cadence (cadence_detect.h CadenceMeter); the verdict waits for
// both, since telecined film combs 2 of 5 frames and must not be taken for interlaced video. Telecine: the status file
// says telecine=1 and pushmpc.lua puts field matching and decimation in front of the filter (the film frames come back
// exactly); interlaced: interlaced=2 and pushmpc.lua turns mpv's own double-rate deinterlacer on, or, without it, lets the
// next instance pass the stream through.
struct IlWatch {
    std::string key;
    bool aside = false;      // the instance was created passing the stream through
    double declared = 0;
    std::mutex mx;
    CombMeter comb;
    pushmpc::content::CadenceMeter cad;
    int seen = 0, flagged = 0;
    bool done = false;
    void Push(const VSAPI* a, const VSFrame* f)
    {
        std::lock_guard<std::mutex> lk(mx);
        if (done) return;
        const int fb = FieldBased(a, f);
        if (seen < 3) Log(std::format("frame {}: _FieldBased {} (a prior; the picture decides)", seen, fb < 0 ? std::string("not set") : std::to_string(fb)));
        ++seen;
        if (fb > 0) ++flagged;
        const CombMeter::Verdict v = comb.verdict() == CombMeter::kMeasuring ? PushLuma(comb, a, f, IlFlag(fb)) : comb.verdict();
        const auto cv = cad.verdict() == pushmpc::content::CadenceMeter::kMeasuring ? PushLuma(cad, a, f) : cad.verdict();
        const bool giveUp = seen >= CombMeter::kGiveUp;
        if (!giveUp && (v == CombMeter::kMeasuring || cv == pushmpc::content::CadenceMeter::kMeasuring)) return;
        done = true;
        const bool telecine = cv == pushmpc::content::CadenceMeter::kTelecine;
        if (v == CombMeter::kMeasuring && !telecine) {   // a still stretch (a seek into one): nothing measured, the instance stays as it was made
            Log(ProgressiveWhy(comb, v, flagged, seen) + (aside ? "; the stream keeps passing through (the earlier verdict stands)" : ""));
            return;
        }
        const bool il = !telecine && v == CombMeter::kInterlaced;
        RememberInterlace(key, il ? kIlInterlaced : telecine ? kIlTelecine : kIlProgressive, comb.measured(), comb.combed());
        const std::string tcWhy = std::format("telecine: 2:3 pulldown measured ({} of {} moving frames combed, {:.0f} % of them on phases {}-{} of the cycle of five, {})",
                                              cad.combed(), cad.measured(), 100 * cad.phaseShare(), cad.phase(), (cad.phase() + 1) % 5,
                                              cad.topFieldFirst() ? "top field first" : "bottom field first");
        if (telecine) Log(tcWhy + "; pushmpc.lua puts field matching and decimation in front of the filter");
        else if (il) Log("interlaced: " + IlWhy(comb.combed(), comb.measured(), comb.topFirst(), comb.bottomFirst(), comb.parityMeasured()));
        else Log(ProgressiveWhy(comb, v, flagged, seen));
        const bool reload = telecine || il != aside;
        if (reload && !telecine) Log(il ? "interlaced: this instance generates frames; pushmpc.lua deinterlaces the stream (mpv's own deinterlacer, double rate) or lets the next instance pass it through"
                                        : "this instance passes the stream through (an earlier verdict on a stream of the same size and rate); pushmpc.lua adds the filter again for frame generation");
        const StreamMemo m = Recall(key);
        if (FILE* sf = std::fopen(StatusPath().c_str(), "w")) {
            std::fprintf(sf, "fps=%.4f\ndeclared=%.4f\nclass=%d\nclass_name=%s\ncg=%d\nreload=0\ninterlaced=%d\ntelecine=%d\ntelecine_order=%s\ninterlace_reload=%d\nwhy=%s\n", m.fps, declared, m.cls,
                         pushmpc::content::ClassName(m.cls), m.cg ? 1 : 0, il ? kIlInterlaced : kIlProgressive, telecine ? 1 : 0, cad.topFieldFirst() ? "tff" : "bff", reload ? 1 : 0,
                         (telecine ? tcWhy : il ? IlWhy(comb.combed(), comb.measured(), comb.topFirst(), comb.bottomFirst(), comb.parityMeasured()) : ProgressiveWhy(comb, v, flagged, seen)).c_str());
            std::fclose(sf);
        }
    }
};

// the first frames of a clip of known length, read at once: the combing and the cadence on the same frames until both
// have a verdict (InterlaceMeter: telecine wins), at most the look's budget, then Finish() (a short clip, a still)
struct IlProbe { InterlaceMeter::Verdict v = InterlaceMeter::kMeasuring; int measured = 0, combed = 0, top = 0, bottom = 0, judged = 0, seen = 0, flagged = 0, firstFb = -1; bool still = false, doubled = false; std::string error, cadence; };
inline IlProbe ProbeInterlace(VSNode* node, const VSAPI* a)
{
    IlProbe r;
    InterlaceMeter im;
    const VSVideoInfo* vi = a->getVideoInfo(node);
    int budget = CombMeter::kProbe;
    for (int n = 0; n < vi->numFrames && n < budget && im.verdict() == InterlaceMeter::kMeasuring; ++n) {
        char err[256] = "";
        const VSFrame* f = a->getFrame(n, node, err, sizeof err);
        if (!f) { r.error = err; break; }
        const int fb = FieldBased(a, f);
        if (n == 0) { r.firstFb = fb; if (fb == 0) budget = CombMeter::kProbeFlagged; }   // flagged progressive: the shorter look
        if (fb > 0) ++r.flagged;
        ++r.seen;
        PushLuma(im, a, f, IlFlag(fb));
        a->freeFrame(f);
    }
    r.v = im.Finish(); r.measured = im.measured(); r.combed = im.combed(); r.still = im.still(); r.doubled = im.doubledAmbiguous();
    r.top = im.comb().topFirst(); r.bottom = im.comb().bottomFirst(); r.judged = im.comb().parityMeasured();
    if (r.v == InterlaceMeter::kTelecine) {
        const auto& c = im.cadence();
        r.cadence = std::format("{} of {} moving frames combed, {:.0f} % of them on phases {}-{} of the cycle of five, {}", c.combed(), c.measured(),
                                100 * c.phaseShare(), c.phase(), (c.phase() + 1) % 5, c.topFieldFirst() ? "top field first" : "bottom field first");
    }
    return r;
}

// the decision at create: aside = pass the clip through (node: what to output), else node is what the backend reads
// (an unknown-length source wrapped in its measuring guard: it hands a flagged end frame on only once a PushMPC backend
// takes it, eof_guard.h). The reference to node passes on.
struct IlDecision { bool aside = false, telecine = false; VSNode* node = nullptr; std::string why; };   // telecine: aside for 2:3 pulldown (known length)
inline IlDecision DecideInterlace(VSNode* node, VSCore* core, const VSAPI* a)
{
    IlDecision d;
    const VSVideoInfo* vi = a->getVideoInfo(node);
    const std::string key = StreamKey(*vi);
    if (vi->numFrames >= kUnknownLengthFrames) {
        const StreamMemo m = Recall(key);
        auto w = std::make_shared<IlWatch>();
        w->key = key; w->aside = m.il == kIlInterlaced;
        w->declared = vi->fpsNum > 0 && vi->fpsDen > 0 ? double(vi->fpsNum) / double(vi->fpsDen) : 0.0;
        d.aside = w->aside;
        if (d.aside) d.why = IlWhy(m.ilCombed, m.ilMeasured) + ", on this stream before";
        d.node = WatchUnknownLength(node, core, a, [w](const VSAPI* api, const VSFrame* f, int) { w->Push(api, f); });
        if (d.aside) Log("interlaced: " + d.why + ": the clip passes through at the source rate (measured again as it plays)");
        else Log("interlacing: measured on the first frames as they pass (field combing; _FieldBased is only a prior)");
        return d;
    }
    const IlProbe p = ProbeInterlace(node, a);
    d.node = node;
    d.aside = p.v == InterlaceMeter::kInterlaced || p.v == InterlaceMeter::kTelecine;
    RememberInterlace(key, p.v == InterlaceMeter::kTelecine ? kIlTelecine : p.v == InterlaceMeter::kInterlaced ? kIlInterlaced : kIlProgressive, p.measured, p.combed);
    if (p.v == InterlaceMeter::kTelecine) {
        d.telecine = true;
        d.why = "telecine: 2:3 pulldown measured (" + p.cadence + ")";
        Log(std::format("{}: the clip passes through unchanged ({} frames at {}/{} fps; VapourSynth's core has no field matcher: inverse-telecine it in "
                        "the script first, e.g. VIVTC's VFM + VDecimate, for frame generation on the film's own frames); _FieldBased {} on frame 0, {} of {} "
                        "frames flagged (a prior)", d.why, vi->numFrames, vi->fpsNum, vi->fpsDen, p.firstFb, p.flagged, p.seen));
    } else if (d.aside) {
        d.why = IlWhy(p.combed, p.measured, p.top, p.bottom, p.judged);
        Log(std::format("interlaced: {}: the clip passes through unchanged ({} frames at {}/{} fps); _FieldBased {} on frame 0, {} of {} frames flagged (a prior)", d.why,
                        vi->numFrames, vi->fpsNum, vi->fpsDen, p.firstFb, p.flagged, p.seen));
    } else {
        Log(std::format("progressive (measured): {} of {} moving frames combed (field order: top first on {}, bottom first on {} of {} judged frames){} in the first {} frames; _FieldBased {} on frame 0, {} flagged interlaced (a prior){}",
                        p.combed, p.measured, p.top, p.bottom, p.judged,
                        p.doubled ? " (doubled-ambiguous: line-doubled frames with no field order and no flag, treated as progressive)"
                                  : p.still ? " (too little motion to tell: treated as progressive)" : "", p.seen, p.firstFb, p.flagged,
                        p.error.empty() ? std::string() : "; reading stopped: " + p.error));
    }
    return d;
}

} // namespace pmvs
