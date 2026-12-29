// ContentDetect on the VapourSynth routes (pushmpc.Enhance: pushcore, portable, ml): what the picture is and the real
// frame rate, measured on the frames the filter reads (planes + _DurationNum/_DurationDen), never from names or the
// container's rate.
//
// A VapourSynth filter declares its rate and frame count when it is created, before any frame exists, and mpv reloads the
// script on every seek and on a filter change. So the measurement is kept per stream in the process (the plugin stays
// loaded across reloads) and used by the next instance; and it is published in a small status file
// (<temp>/pushmpc-vs-<pid>.txt) that pushmpc.lua reads: when the measured rate or class differs from what the running
// instance was created with, the script re-adds the filter once (as a seek would), and the new instance starts with them.
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include "VapourSynth4.h"
#include "vslog.h"
#include "../../../logic/content/content_detect.h"
#include "../../../logic/number.h"
#include "../../../platform/core/core_notes.h"   // what a look takes goes to the core's account
#include "../../../platform/os/status_file.h"   // live_show.h, with the status text as files for pushmpc-status.lua
#include "pushmpc/content_model.h"     // the image model (only with PUSHMPC_CONTENT_MODEL: pmml linked)
#include <memory>
#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace pmvs {

// il: the interlace verdict measured on this stream (vs_interlace.h): 0 not yet, kIlProgressive, kIlInterlaced, kIlTelecine
inline constexpr int kIlProgressive = 1, kIlInterlaced = 2, kIlTelecine = 3;   // telecine: 2:3 pulldown (cadence_detect.h)
struct StreamMemo { double fps = 0; int cls = 0; bool cg = false; int il = 0, ilMeasured = 0, ilCombed = 0;   // cg: drawn, rendered 3D CG
                    int nrCut = 0; int64_t nrFile = -1; };   // W4h: NR Auto's cut hold (pm::NrMemoAsk / NrMemoStart) and the file it belongs to
// the status file pushmpc.lua reads (<temp>/pushmpc-vs-<pid>.txt)
inline std::string StatusPath() { return pm::SideFile("vs"); }
// a setting of the user's that the open filter cannot take (another size or count of the clip, PushMPC switched on or off, an engine that takes none): the
// player's script adds it again now (pushmpc.lua: "reopen=1"; not one of its counted re-adds for what Auto measured). A new filter forgets it
inline std::atomic<bool>& ReopenAsked() { static std::atomic<bool> asked{ false }; return asked; }
inline void AskReopen()
{
    if (ReopenAsked().exchange(true)) return;
    if (FILE* f = std::fopen(StatusPath().c_str(), "a")) { std::fputs("\nreopen=1\n", f); std::fclose(f); }
}
inline std::mutex& MemoLock() { static std::mutex m; return m; }
inline std::map<std::string, StreamMemo>& Memo() { static std::map<std::string, StreamMemo> m; return m; }
inline std::string StreamKey(const VSVideoInfo& vi)
{
    return std::to_string(vi.width) + "x" + std::to_string(vi.height) + ":" + std::to_string(vi.format.bitsPerSample) + ":" + std::to_string(vi.fpsNum) + "/" + std::to_string(vi.fpsDen);
}
inline StreamMemo Recall(const std::string& key) { std::lock_guard<std::mutex> lk(MemoLock()); auto it = Memo().find(key); return it == Memo().end() ? StreamMemo{} : it->second; }

// the declared rate replaced by the measured one of the same stream (kept from an earlier instance), when they differ by
// more than 5 % (a "29.97" tag on a 24p body); NTSC fractions kept exact. Returns the stream key.
inline std::string ApplyMeasuredRate(VSVideoInfo& vi, std::string* note = nullptr)
{
    const std::string key = StreamKey(vi);
    const StreamMemo m = Recall(key);
    const double declared = vi.fpsNum > 0 && vi.fpsDen > 0 ? double(vi.fpsNum) / double(vi.fpsDen) : 0.0;
    if (m.fps > 1.0 && (declared <= 0 || std::fabs(m.fps - declared) / m.fps > 0.05)) {
        int64_t num = int64_t(std::llround(m.fps * 1000.0)), den = 1000;
        double bestErr = 0.004;   // the closest common rate within 0.4 %
        for (const auto& r : { std::pair<int64_t, int64_t>{ 24000, 1001 }, { 24, 1 }, { 25, 1 }, { 30000, 1001 }, { 30, 1 }, { 50, 1 }, { 60000, 1001 }, { 60, 1 }, { 120000, 1001 }, { 120, 1 } }) {
            const double e = std::fabs(m.fps - double(r.first) / double(r.second)) / m.fps;
            if (e < bestErr) { bestErr = e; num = r.first; den = r.second; }
        }
        if (note) *note = pm::Printed("the frame rate measured from the frames' durations (%.3f fps) replaces the declared %.3f", m.fps, declared);
        vi.fpsNum = num; vi.fpsDen = den;
    }
    return key;
}
// P791: the source rate MlCreate runs a clip at, for MlCreate and Choose's estimate alike: the stream's measured rate when an
// earlier instance remembered one (ApplyMeasuredRate), else the declared; neither: 23.976 (MlCreate's default).
// MlCreate applies the rate to its own vi once (it needs the key and the note) and reads RateOf from it
inline double RateOf(const VSVideoInfo& applied)
{
    return applied.fpsNum > 0 && applied.fpsDen > 0 ? double(applied.fpsNum) / double(applied.fpsDen) : 23.976;
}
// what the app and the status text see of an engine filter, from its making to its end (platform/os/status_file.h)
struct Shown {
    pm::live::Held now;
    void As(const char* engine, const VSVideoInfo& in, const VSVideoInfo& out, int k) { now->Say(pm::live::EngineFacts(engine, unsigned(in.width), unsigned(in.height), unsigned(out.width), unsigned(out.height), RateOf(in), k)); }
    // the clip goes on as it is. Why something the user switched on does not run is still said: the watch behind the clip keeps the record (pushmpc_vs.cpp Watched)
    void Passes(const pm::live::Lack& lack, const VSVideoInfo& vi) { if (!lack.why.empty()) As("", vi, vi, 1); }
};
inline double RunFps(const VSVideoInfo& declared)
{
    VSVideoInfo v = declared;
    ApplyMeasuredRate(v);
    return RateOf(v);
}
// P798: RunFps for a clip known only by its numbers (pushmpc.SelectBackend's width / height / bits / fpsnum / fpsden): the
// fields StreamKey reads, so the script's estimate finds the rate MlCreate remembered for the same stream. bits 0 (a script
// without it) matches no stream: the declared rate, as before. A rate missing on either side: 0/0 (none declared)
inline double RunFpsOf(int width, int height, int bits, int64_t fpsNum, int64_t fpsDen)
{
    VSVideoInfo v{};
    v.width = width; v.height = height; v.format.bitsPerSample = bits;
    if (fpsNum > 0 && fpsDen > 0) { v.fpsNum = fpsNum; v.fpsDen = fpsDen; }
    return RunFps(v);
}

class VsContent {
public:
    void Init(const std::string& key, const VSVideoInfo& declared, int createdClass, bool createdCg = false)
    {
        m_createdCg = createdCg;
        m_key = key; m_declared = declared.fpsNum > 0 && declared.fpsDen > 0 ? double(declared.fpsNum) / double(declared.fpsDen) : 0.0;
        m_createdClass = createdClass; m_det.Reset(); m_iv.Reset(); m_t = 0; m_last = -2;
    }
    // one source frame, in the order the filter reads them (s = source index)
    void Push(const VSAPI* a, const VSFrame* f, int64_t s)
    {
        if (!f || s == m_last) return;
        const bool disc = s != m_last + 1;
        m_last = s;
        const pm::NotedWork look{ notes, pm::measure::element::PictureLook };
        const VSMap* p = a->getFramePropertiesRO(f);
        int e1 = 0, e2 = 0;
        const int64_t dn = a->mapGetInt(p, "_DurationNum", 0, &e1), dd = a->mapGetInt(p, "_DurationDen", 0, &e2);
        const double dur = !e1 && !e2 && dn > 0 && dd > 0 ? double(dn) / double(dd) : (m_declared > 0 ? 1.0 / m_declared : 1.0 / 23.976);
        if (disc) m_det.Discontinuity();
        bool changed = m_iv.Push(m_t, disc);
        const VSVideoFormat* vf = a->getVideoFrameFormat(f);
        const int w = a->getFrameWidth(f, 0), h = a->getFrameHeight(f, 0);
        if (vf && vf->colorFamily == cfYUV && vf->subSamplingW == 1 && vf->subSamplingH == 1 && vf->sampleType == stInteger) {
            using namespace pushmpc::content;
            const Cells c = vf->bytesPerSample == 1
                ? CellsFromYuv(a->getReadPtr(f, 0), a->getStride(f, 0), a->getReadPtr(f, 1), a->getReadPtr(f, 2), a->getStride(f, 1), w, h, 8, true)
                : CellsFromYuv(reinterpret_cast<const uint16_t*>(a->getReadPtr(f, 0)), a->getStride(f, 0) / 2, reinterpret_cast<const uint16_t*>(a->getReadPtr(f, 1)),
                               reinterpret_cast<const uint16_t*>(a->getReadPtr(f, 2)), a->getStride(f, 1) / 2, w, h, vf->bitsPerSample, true);
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
            {   // the image model: a thumbnail about once a second on its own thread, the latest result into the detector
                if (!m_model) m_model = std::make_unique<ContentModel>([](const std::string& s) { Log(s); });
                double p, pt;
                double pc; if (m_model->Take(p, pt, pc)) m_det.SetImageEvidence(p, pt, pc);
                if (!m_model->Failed() && (m_modelNext < 0 || m_t >= m_modelNext || m_t < m_modelNext - 5.0)) {
                    m_modelNext = m_t + 1.0;
                    auto in = vf->bytesPerSample == 1
                        ? ClipInput(a->getReadPtr(f, 0), a->getStride(f, 0), a->getReadPtr(f, 1), a->getReadPtr(f, 2), a->getStride(f, 1), w, h, 8, true)
                        : ClipInput(reinterpret_cast<const uint16_t*>(a->getReadPtr(f, 0)), a->getStride(f, 0) / 2, reinterpret_cast<const uint16_t*>(a->getReadPtr(f, 1)),
                                    reinterpret_cast<const uint16_t*>(a->getReadPtr(f, 2)), a->getStride(f, 1) / 2, w, h, vf->bitsPerSample, true);
                    if (!in.empty()) m_model->Offer(std::move(in), m_t);
                }
            }
#endif
            if (m_det.Push(c, m_t) && (m_det.Current().cls != m_cls || m_det.Current().cg != m_cg)) { m_cls = m_det.Current().cls; m_cg = m_det.Current().cg; changed = true; }
        }
        m_t += dur;
        if (changed) Publish();
    }
    // a host that gives each pair of pictures its own count (vs_pace.h): the container's rate stays what it plans with, and no other rate measured here is
    // a reason for the script to add the filter again, nor kept for the next instance
    void HostPaces() { m_hostPaces = true; }
    // a host that can change its plan while it runs: it is asked first (ClassMoved), and the script's re-add only where it says so (AskReload)
    void HostDecides() { m_hostDecides = true; }
    bool ClassMoved() const { return m_hostDecides && ClassReload(m_cls, m_cg); }
    void PlanMade(int cls, bool cg) { m_createdClass = cls; m_createdCg = cg; Write(); }
    void AskReload() { m_hostDecides = false; Write(); }
    int Class() const { return m_cls; }
    bool Cg() const { return m_cg; }
    double Fps() const { return m_iv.fps(); }
    // W4h: NR Auto's cut hold. nrAsk(cls, cg): the memo's nrCut to write with a class re-add (pm::NrMemoAsk; the host logs);
    // set by pushmpc_vs.cpp after Init
    std::function<int(int, bool)> nrAsk;
    std::shared_ptr<pm::CoreNotes> notes;   // the core's host sets it; none: nobody hears it
    void SetFile(int64_t file) { m_file = file; }
    // the held instance at the cut: memo nrCut = 2 for this file, and one status write with reload=1 + nr_cut=1 (from the
    // memo: this instance's detector may not have measured yet); later writes keep asking (a re-measure must not clear it)
    void ReleaseNr(bool reload)
    {
        {
            std::lock_guard<std::mutex> lk(MemoLock());
            StreamMemo& e = Memo()[m_key];
            e.nrCut = 2; e.nrFile = m_file;
        }
        m_nrReleased = reload;
        Write();
    }
    // the hold ended without a cut (the class left hand-drawn, NR stopped, Auto off): the memo forgets it
    void ClearNr() { std::lock_guard<std::mutex> lk(MemoLock()); auto it = Memo().find(m_key); if (it != Memo().end() && it->second.nrCut == 1) it->second.nrCut = 0; }
private:
    bool ClassReload(int c, bool cg) const
    {
        using pushmpc::content::kDrawn;
        return c != 0 && ((c == kDrawn) != (m_createdClass == kDrawn) || (c == kDrawn && cg != m_createdCg));   // only what changes Auto
    }
    void Publish()
    {
        {   // the interlace verdict (vs_interlace.h) stays
            std::lock_guard<std::mutex> lk(MemoLock());
            StreamMemo& e = Memo()[m_key];
            if (!m_hostPaces) e.fps = m_iv.fps();
            e.cls = m_cls; e.cg = m_cg;
            // W4h: a class re-add carries NR Auto's hold ask (1) or clears it (0) for this file
            if (nrAsk && ClassReload(e.cls, e.cg) && !(e.nrCut == 2 && e.nrFile == m_file)) { e.nrCut = nrAsk(e.cls, e.cg); e.nrFile = m_file; }
        }
        Write();
    }
    void Write()
    {
        StreamMemo m;
        { std::lock_guard<std::mutex> lk(MemoLock()); m = Memo()[m_key]; }
        if (m_hostPaces) m.fps = m_iv.fps();
        if (FILE* f = std::fopen(StatusPath().c_str(), "w")) {
            // reload = 1 when the running instance was created with another rate or class (pushmpc.lua re-adds the filter),
            // or when it released NR Auto's cut hold (W4h: nr_cut=1)
            const bool rate = !m_hostPaces && m.fps > 1.0 && m_declared > 0 && std::fabs(m.fps - m_declared) / m.fps > 0.05;
            const bool cls = !m_hostDecides && ClassReload(m.cls, m.cg);
            pm::Print(f, "fps=%.4f\ndeclared=%.4f\nclass=%d\nclass_name=%s\ncg=%d\nreload=%d\n", m.fps, m_declared, m.cls, pushmpc::content::ClassName(m.cls), m.cg ? 1 : 0, (rate || cls || m_nrReleased) ? 1 : 0);
            if (m_nrReleased) std::fprintf(f, "nr_cut=1\n");
            if (ReopenAsked()) std::fprintf(f, "reopen=1\n");
            // this instance generates frames: measured interlaced, it asks for the re-add that passes the stream through
            // telecine (2:3 pulldown): pushmpc.lua puts field matching in front of the filter and adds it again
            std::fprintf(f, "interlaced=%d\ntelecine=%d\ninterlace_reload=%d\n", m.il == kIlInterlaced ? kIlInterlaced : m.il ? kIlProgressive : 0, m.il == kIlTelecine ? 1 : 0,
                         m.il == kIlInterlaced || m.il == kIlTelecine ? 1 : 0);
            // why: the last window's drawn probability, the integrator, the image model's part and the window's features
            // (pushmpc.lua logs the file on a re-add; bug reports)
            const pushmpc::content::State& st = m_det.Current();
            pm::Print(f, "why=pd %.3f logodds %.2f image %d cgshare %.2f windows %u;", st.drawnShare, st.logOdds, st.imageEvidence ? 1 : 0, st.cgShare, unsigned(st.windows));
            for (int i = 0; i < pushmpc::content::kFeatureCount; ++i) pm::Print(f, " %s=%.4g", pushmpc::content::FeatureName(i), st.feat[i]);
            std::fprintf(f, "\n");
            std::fclose(f);
        }
    }
    pushmpc::content::ContentDetector m_det;
    pushmpc::content::IntervalMeter m_iv;
    std::string m_key;
    double m_declared = 0, m_t = 0;
    int64_t m_last = -2;
    int m_cls = 0, m_createdClass = 0;
    bool m_hostDecides = false, m_hostPaces = false;
    bool m_cg = false, m_createdCg = false;
    int64_t m_file = -1;          // W4h: the player's file number (the memo's NR hold belongs to it)
    bool m_nrReleased = false;    // W4h: this instance released NR Auto's hold (its writes ask for the re-add)
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
    std::unique_ptr<pushmpc::content::ContentModel> m_model;
    double m_modelNext = -1;
#endif
};

// _FieldBased as the interlace meters' flag (+1 interlaced, -1 unknown; never 0): 1 / 2 -> +1. 0 counts as unknown, not
// progressive: mpv's vf_vapoursynth writes 0 on every frame its decoder did not mark interlaced (the y4m files mpv plays
// say progressive for all) and source filters fill it the same way, so a 0 cannot be told from a stated progressive.
// A wrong progressive call latches for the whole file, so only a stated interlaced flag is believed.
inline int IlFlag(int fieldBased) { return fieldBased == 1 || fieldBased == 2 ? 1 : -1; }
// the give-up's reason: line-doubled frames left unjudged for want of a flag, or a still stretch
inline const char* GiveUpWhy(const pushmpc::content::CombMeter& c)
{
    return c.skippedDoubled() >= pushmpc::content::CombMeter::kNeed
               ? " (doubled-ambiguous: line-doubled frames with no field order and no interlaced flag, treated as progressive)"
               : " (too little motion to tell: treated as progressive)";
}

} // namespace pmvs
