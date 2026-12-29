// bounded_engine: an engine of the add-on whose calls come back (base/bounded_calls.h). Kodi's player thread waits for one as long as the film can (logic/auto/step/patience.h); from a call
// that stands on the engine answers "no" at once, with the reason, and the film goes on without it: its own pictures, at the rate and the size Kodi was told.
//   What a standing call may still read or write: the planes it was given (Lends: held until it is back) and the picture of Kodi's it was to fill (Stands: output_stage.cpp leaves that one
// to it and takes another). OpenEngine (kodi_engine.cpp) hands out nothing else.
#pragma once
#include "kodi_engine.h"
#include "../../../../base/bounded_calls.h"
#include "../../../../logic/auto/step/patience.h"
#include "../../../../platform/os/exit_first.h"
#include <memory>
#include <string>
#include <utility>

namespace pmk {

class BoundedEngine final : public IEngine {
public:
    BoundedEngine(std::unique_ptr<IEngine> e, Left left, double srcFps, double mostMs = pm::step::CallTime::kMostMs)
        : m_first(Facts(*e)), m_time(std::make_shared<pm::step::CallTime>(srcFps, mostMs)), m_calls(std::move(e), pm::step::BoundBy(m_first.names, m_time, [left = std::move(left)](const std::string& why, bool ends) { pm::StayLoaded(kCpuName); if (!ends) left(why); }), m_first) {}   // the thread is in this library, which Kodi lets go of
    std::string Describe() const override { return m_calls.Do("describe", [](IEngine& e, Has& h) { h.words = e.Describe(); }) ? m_calls.Has().words : m_first.words; }
    std::vector<std::string> Names() const override { return m_first.names; }
    bool IsGpu() const override { return m_first.gpu; }
    int OutWidth() const override { return m_first.w; }
    int OutHeight() const override { return m_first.h; }
    Hdr10 Hdr() const override { return m_first.hdr; }
    pm::live::Lack HdrLack() const override { return m_first.hdrLack; }
    bool Push(const pm_yuv& src, bool contiguous, bool makes, std::string& err) override
    {
        return Do("push", err, [=, at = m_at, back = m_back](IEngine& e, Has& h) { e.Comes(at, back); h.ok = e.Push(src, contiguous, makes, h.err); });
    }
    bool PushExternal(const SlotFiller& fill, bool contiguous, bool makes, std::string& err) override
    {
        return Do("push", err, [=](IEngine& e, Has& h) { h.ok = e.PushExternal(fill, contiguous, makes, h.err); });
    }
    bool HavePair() const override { return !m_calls.Away() && m_calls.Has().pair; }
    bool PairIsCut() const override { return !m_calls.Away() && m_calls.Has().cut; }
    bool Generate(float t, const pm_yuv_out& out, std::string& err) override { return Out("make a picture", true, err, [=](IEngine& e, Has& h) { h.ok = e.Generate(t, out, h.err); }); }
    bool Real(bool current, const pm_yuv_out& out, std::string& err) override { return Out("hand out a picture", false, err, [=](IEngine& e, Has& h) { h.ok = e.Real(current, out, h.err); }); }
    void Forget() override { Say([](IEngine& e, Has&) { e.Forget(); }); }
    pm::grain::Wish Grain() const override { return m_first.grain; }
    pm::grain::ShownAs Shown() const override { return m_first.light; }
    void Comes(int64_t at, const pm::grain::Back& back) override { m_at = at; m_back = back; }   // with the push
    void Shows(int64_t at) override { m_shows = at; }                                            // ... and with the output
    bool Laid() const override { return !m_calls.Away() && m_calls.Has().laid; }
    double AnimeMs() const override { return m_calls.Away() ? -1 : m_calls.Has().animeMs; }
    bool Layout(OutLayout& l) const override { l = m_first.layout; return m_first.hasLayout; }
    bool CanImport() const override { return !m_calls.Away() && m_first.imports; }
    int Import(int fd, uint64_t size, std::string& err) override { return Takes(err, [=](IEngine& e, Has& h) { h.id = e.Import(fd, size, h.err); }); }
    void ReleaseImport(int id) override { Say([id](IEngine& e, Has&) { e.ReleaseImport(id); }); }
    uint64_t HostAlignment() const override { return m_calls.Away() ? 0 : m_first.align; }
    int ImportHost(void* ptr, uint64_t size, std::string& err) override { return Takes(err, [=](IEngine& e, Has& h) { h.id = e.ImportHost(ptr, size, h.err); }); }
    bool GenerateInto(float t, int id, std::string& err) override { return Out("make a picture", true, err, [=](IEngine& e, Has& h) { h.ok = e.GenerateInto(t, id, h.err); }); }
    bool RealInto(bool current, int id, std::string& err) override { return Out("hand out a picture", false, err, [=](IEngine& e, Has& h) { h.ok = e.RealInto(current, id, h.err); }); }
    void SetDedup(bool on) override { Say([on](IEngine& e, Has&) { e.SetDedup(on); }); }
    bool LastDup() const override { return !m_calls.Away() && m_calls.Has().dup; }
    EngineStats Stats() const override { return m_calls.Away() ? EngineStats{} : m_calls.Has().stats; }
    int FixedK() const override { return m_first.fixedK; }
    int MaxK() const override { return m_first.maxK; }
    int DecideK(int smoother, double srcFps, double displayHz, std::string& why) override
    {
        // the plan and the count of each pair are the caller's: they go to the engine for this call and come back
        const auto its = std::make_shared<pm::PortablePace>(std::move(pace));
        if (!Do("plan", why, [=](IEngine& e, Has& h) { e.pace = std::move(*its); h.k = e.DecideK(smoother, srcFps, displayHz, h.err); *its = std::move(e.pace); h.ok = true; })) { pace = pm::PortablePace(); return 1; }
        pace = std::move(*its); why = m_calls.Has().err;
        return m_calls.Has().k;
    }
    void Lends(std::shared_ptr<void> planes) override { m_lent = std::move(planes); }
    bool Stands() const override { return m_calls.Away(); }

private:
    // what the engine says of itself: some of it at its open for good, the rest as its last call left it
    struct Has {
        std::vector<std::string> names; std::string words; bool gpu = false, imports = false, hasLayout = false; int w = 0, h = 0, fixedK = 0, maxK = 0; uint64_t align = 0; OutLayout layout; pm::grain::Wish grain; pm::grain::ShownAs light = pm::grain::ShownAs::Films(); Hdr10 hdr; pm::live::Lack hdrLack;
        bool ok = false, pair = false, cut = false, dup = false, laid = false; int k = 1, id = -1; double animeMs = -1; EngineStats stats; std::string err;
    };
    static void Now(const IEngine& e, Has& h) { h.pair = e.HavePair(); h.cut = e.PairIsCut(); h.dup = e.LastDup(); h.laid = e.Laid(); h.animeMs = e.AnimeMs(); h.stats = e.Stats(); }
    static Has Facts(const IEngine& e)
    {
        Has h; Now(e, h); h.names = e.Names(); h.words = e.Describe(); h.gpu = e.IsGpu(); h.imports = e.CanImport(); h.w = e.OutWidth(); h.h = e.OutHeight(); h.fixedK = e.FixedK(); h.maxK = e.MaxK();
        h.align = e.HostAlignment(); h.hasLayout = e.Layout(h.layout); h.grain = e.Grain(); h.light = e.Shown(); h.hdr = e.Hdr(); h.hdrLack = e.HdrLack();
        return h;
    }
    bool Do(const char* what, std::string& err, std::function<void(IEngine&, Has&)> call, uint32_t asked = 0)
    {
        if (!m_calls.Do(what, [call = std::move(call)](IEngine& e, Has& h) { h.ok = false; h.err.clear(); call(e, h); Now(e, h); }, asked, m_lent)) { err = "it stands (" + m_calls.Why() + "): the film goes on without it"; pace.ask.reset(); return false; }
        if (!m_calls.Has().err.empty()) err = m_calls.Has().err;
        return m_calls.Has().ok;
    }
    bool Out(const char* what, bool made, std::string& err, std::function<void(IEngine&, Has&)> call)
    {
        const bool there = Do(what, err, [call = std::move(call), at = m_shows](IEngine& e, Has& h) { e.Shows(at); call(e, h); });
        if (there) m_time->Gave(made);
        return there;
    }
    int Takes(std::string& err, std::function<void(IEngine&, Has&)> call) { return Do("take a buffer", err, [call = std::move(call)](IEngine& e, Has& h) { call(e, h); h.ok = h.id >= 0; }) ? m_calls.Has().id : -1; }
    void Say(std::function<void(IEngine&, Has&)> call) { std::string err; (void)Do("a word to it", err, [call = std::move(call)](IEngine& e, Has& h) { call(e, h); h.ok = true; }); }

    int64_t m_at = pm::grain::kNoTime, m_shows = pm::grain::kNoTime; pm::grain::Back m_back; std::shared_ptr<void> m_lent;
    const Has m_first; const std::shared_ptr<pm::step::CallTime> m_time; mutable pm::BoundedCalls<IEngine, Has> m_calls;
};

}  // namespace pmk
