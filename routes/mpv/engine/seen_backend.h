// Colour vision assist behind an engine of this module that does not lay it over its pictures itself (Backend::Sees), on the processor: the last Backend between the module's entry (pmeng_module.cpp, where a film's
// engine opens) and the engine's, behind film grain removal too (grain_backend.h). The pictures, their numbers and their order stay the engine's; each is changed once, in the filter's own memory.
#pragma once
#include <memory>
#include <string>
#include <utility>
#include "../../../engines/gpu/film_around.h"
#include "film_seen.h"
#include "yuv_io.h"

namespace pme {

using pmvs::gpu::SeeingOf;
// film grain removal and the assist, around an engine that does neither. What the film is: as the stream says it, for nothing here but its size and rate counts
inline pmvs::gpu::Around AroundOf(const pmvs::PortableSettings& s, const Options& o, const pmeng_stream& st, double fps)
{
    const int w = int(st.width), h = int(st.height); return pmvs::gpu::AroundFilm(GrainWish(s, o, fps), { w, h }, SeeingOf(s, pm::vision::FilmOf(s.vision, ColourOf(st)), w, h, fps));
}

class SeenBackend final : public HandsOn {
public:
    SeenBackend(std::unique_ptr<Backend> e, FilmSeen seen, pmvs::portable::Seeing as, const pmvs::portable::Seen& verdict, const pmeng_output& out)
        : HandsOn(std::move(e)), m_seen(std::move(seen)), m_as(std::move(as)), m_out(out), m_why(verdict.why.empty() ? "" : pm::live::StaysWords(verdict.why)), m_lack(verdict.lack) { Lay(); }
    int Submit(const pmeng_image& src, int64_t pts, uint32_t flags) override { if (m_seen.Came(src)) Lay(); return Said(engine->Submit(src, pts, flags)); }
    int Write(const pmeng_image& dst) override
    {
        const int r = Said(engine->Write(dst)); if (r == PMENG_OK && m_lays) m_lays->over(yuv::PlanesIn(dst), int(dst.width), int(dst.height));
        return r;
    }
    int Describe(pmeng_output& out) override { const int r = Said(engine->Describe(out)); if (r < 0) return r; if (!r) out = m_out; m_seen.Side(out, false); return 1; }

private:
    void Lay()
    {
        m_as.film = m_seen.Film(); m_lays.reset(); if (!m_seen.On()) return;
        m_lays = std::make_unique<pmvs::portable::SeenLayer>(m_as, yuv::Ten(m_out.fmt) ? 10 : 8, yuv::ShiftOf(m_out.fmt)); m_seen.Went(m_why, m_lack);
    }
    FilmSeen m_seen; pmvs::portable::Seeing m_as; pmeng_output m_out; std::string m_why; pm::live::Lack m_lack; std::unique_ptr<pmvs::portable::SeenLayer> m_lays;   // m_out: as the engine opened; m_why, m_lack: where the film does not keep up with it
};

// the engine as it was where there is nothing to do
inline std::unique_ptr<Backend> LaySeen(std::unique_ptr<Backend> engine, const pmeng_stream& st, const Options& o, pmeng_output& out)
{
    if (engine->Sees() || out.mem != PMENG_MEM_CPU) return engine;
    FilmSeen seen; seen.Open(st, o, pm::RouteId(engine->Route())); if (!seen.Asked()) return engine;
    const pmvs::PortableSettings s = SettingsOf(o, pm::RouteId(engine->Route())); const double fps = FpsOf(st); const pmvs::gpu::Around around = AroundOf(s, o, st, fps);
    return std::make_unique<SeenBackend>(std::move(engine), std::move(seen), SeeingOf(s, seen.Film(), int(out.width), int(out.height), fps), around.seen, out);
}

}  // namespace pme
