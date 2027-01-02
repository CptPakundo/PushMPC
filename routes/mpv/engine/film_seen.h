// What an mpv film is, as its host says it (FilmIs), and Colour vision assist over it (FilmSeen), for every engine of this module: one that lays the assist over its pictures itself, and the processor's
// step behind one that does not. mpv says what a film is with its first picture only: the open goes by the stream's matrix, and the first picture is right (Came)
#pragma once
#include <cstdio>
#include <utility>
#include "../../../logic/hdr/side_trace.h"       // what stays of a changed picture's side data
#include "../../../logic/picture/vision_film.h"
#include "engine.h"
#include "file_pace.h"   // SettingsOf
#include "yuv_io.h"      // Ten

namespace pme {

class FilmIs {
public:
    void Open(const pmeng_stream& st, int bits) { m_w = int(st.width); m_h = int(st.height); m_said = ColourOf(st); m_is = ExpectedOf(st, bits); }
    bool Came(const pmeng_image& p)   // true: this is the first one
    {
        if (std::exchange(m_came, true)) return false;
        m_is = pm::Completed(ColourOf(p).Or(m_said), pm::kMpvTakes, m_w, m_h); m_dolby = pm::DvOfRpu(p.dovi, p.dovi_rpu_profile, p.dovi_bl_full_range != 0); return true;
    }
    const pm::FilmColour& Colour() const { return m_is; }
    pm::DvIn Dolby() const { return m_dolby; }
private:
    int m_w = 0, m_h = 0; bool m_came = false; pm::FilmColour m_said, m_is; pm::DvIn m_dolby = pm::DvIn::NotP5;
};

class FilmSeen {
public:
    void Open(const pmeng_stream& st, const Options& o, pm::RouteId route) { m_wish = SettingsOf(o, route).vision; m_is.Open(st, yuv::Ten(st.fmt) ? 10 : 8); Take(); }
    // at each picture, before it goes in. true: what the film was opened as does not hold, and it matters: whoever lays the assist has to be set up again
    bool Came(const pmeng_image& p)
    {
        if (!m_is.Came(p)) return false;
        const pm::vision::Film was = m_film; Take(); if (Asked() && m_film.foreign) Say(pm::vision::kForeign, { kRow, "dolby" });
        return Asked() && !(was == m_film);
    }
    const FilmIs& Is() const { return m_is; }
    const pm::vision::Film& Film() const { return m_film; }
    bool Asked() const { return m_wish.On(); }
    bool On() const { return m_film.On(); }        // it is to run
    bool Runs() const { return On() && !m_left; }  // ... and nobody left it out
    // how it went, each time it was set up: why it was left out, or that it stays though the film does not keep up with it ("": it runs)
    void Went(const std::string& why, pm::live::Lack lack)
    {
        m_left = !pm::live::Runs(lack); if (!On()) return;
        Say(m_left ? why : pm::vision::Words(m_film) + (why.empty() ? "" : "; " + why), std::move(lack));
    }
    // what is told of each picture's side data: no per-picture light, and no Dolby Vision, goes on with a picture that was changed. rewritten: HDR was made of it. Of a film in HDR the filter hears that what
    // leaves is HDR, with the picture's own names for it, or it does not look at its side data at all; an engine that names its own has said so itself
    void Side(pmeng_output& out, bool rewritten) const
    {
        out.keep_dynamic_hdr = pm::OutputSideRule(m_is.Dolby(), false, rewritten, Runs()).perPicture;
        Lacks(out);
        if (Runs() && !rewritten && m_is.Colour().Hdr() && !out.hdr_output) out.hdr_output = 1, out.range = out.matrix = out.primaries = out.transfer = 0;
    }
    void Lacks(pmeng_output& out) const { if (Asked()) std::snprintf(out.lacks, sizeof(out.lacks), "%s", pm::live::WithLack(out.lacks, m_lack).c_str()); }   // a side engine's module has no record: whoever loaded it hears it so
private:
    static constexpr const char* kRow = pm::settings::kTable[pm::settings::kRow_colourVision].key;
    void Take() { m_film = pm::vision::FilmOf(m_wish, m_is.Colour(), m_is.Dolby() == pm::DvIn::P5); }
    void Say(const std::string& words, pm::live::Lack lack)
    {
        Log("Colour vision assist: " + words); lack.row = kRow; m_lack = std::move(lack);
#ifndef PME_SIDECAR
        pm::live::Held::Lacks(m_lack);
#endif
    }
    FilmIs m_is; pm::vision::Wish m_wish; pm::vision::Film m_film; bool m_left = false; pm::live::Lack m_lack{ kRow };
};

}  // namespace pme
