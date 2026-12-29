// An ordinary film shown in HDR by the portable GPU engine, for both of its hosts here (vulkan_backend.cpp, vulkan_host_backend.cpp): whether, by which curve (logic/settings/to_curve.h CurveFor),
// and what the filter tells mpv of the pictures. mpv says what a film is with its first picture only: the open goes by the stream's matrix, and the first picture is right (Came)
#pragma once
#include "player_screen.h"
#include "gpu_engine.h"

namespace pme {

class HdrShown {
public:
    static constexpr int kUnnamed = 2, kHlg = 18;   // H.273
    void Open(const pmeng_stream& st, const Options& o, bool ten, double fps)
    {
#ifndef __APPLE__   // mpv's window on a Mac does not say what the screen shows, and nobody has seen it there
        m_takes = Opt(o, "takes_hdr10") == "1" && Opt(o, "own_pictures") != "1";
#endif
        if (!m_takes) return;
        m_by = HdrBy(o);
        m_src.w = st.width; m_src.h = st.height; m_src.tenBit = ten; if (fps > 1) m_src.fps = fps;
        const bool wide = Named(st.matrix) && st.matrix != kRgb ? st.matrix == pm::YuvColour::kBt2020 : ten && st.width > pm::kFullHdW;
        const int plain = st.width < 1280 && st.height <= 576 ? pm::YuvColour::kBt601 : pm::YuvColour::kBt709;   // as mpv shows a film that names none
        Is({ Named(st.matrix) && st.matrix != kRgb ? st.matrix : wide ? pm::YuvColour::kBt2020 : plain, st.range }, Named(st.primaries) ? st.primaries == pm::YuvColour::kBt2020 : wide,
           Named(st.transfer) ? st.transfer == kPq || st.transfer == kHlg : ten && wide);
    }
    // the first picture: what the film is. true: the engine has to be set up again (To)
    bool Came(const pmeng_image& p)
    {
        if (!m_takes || std::exchange(m_came, true)) return false;
        const Film was = m_is; pm::YuvColour c = m_is.codes; if (Named(p.matrix) && p.matrix != kRgb) c.matrix = p.matrix; if (p.range > 0) c.range = p.range;
        Is(c, Named(p.primaries) ? p.primaries == pm::YuvColour::kBt2020 : m_is.wide, Named(p.transfer) ? p.transfer == kPq || p.transfer == kHlg : m_is.hdr);
        return !(was == m_is) && (m_curve || m_had);
    }
    void To(pmvs::gpu::Config& c)
    {
        c.hdr.reset(); if (m_curve) c.hdr.emplace(*m_curve, m_is.codes, m_is.wide);
        c.hdrMayGo = m_by.ByAuto(); m_had = m_curve.has_value();
    }
    bool ByAuto() const { return m_by.ByAuto(); }
    // the engine's own word on it, for the log, the app and the film (left out once, Auto's is out in it); and why it stays off where the user said On
    void Tell(const pmvs::gpu::Engine& e) const
    {
        if (m_takes && m_by.set.sdrToHdr == 1 && !m_is.hdr && m_by.screen.hdr == 0) { Log("vulkan: SDR to HDR left out: the player shows no HDR here"); pm::live::Held::Lacks({ kSdrToHdr, "screen" }); }
        if (m_had && ByAuto() && !e.Cfg().hdr) FilmLate();
        if (const auto& hdr = e.Cfg().hdr) return Log(pm::Printed("vulkan: SDR to HDR: PushMPC's curve, up to %.0f cd/m2", double(hdr->curve.Peak())));
        if (m_takes && m_is.hdr) Log("vulkan: SDR to HDR: none, the film is in HDR itself");
        if (const auto& l = e.Light(); !l.words.empty()) { Log("vulkan: " + l.words); pm::live::Lack lack = l.lack; lack.row = kSdrToHdr; pm::live::Held::Lacks(lack); }
    }
    // what leaves, as the filter tells it. Nothing is said of a stream that was never to be shown in HDR: it keeps its own
    bool Describe(pmeng_output& out, const pmvs::gpu::Engine& e) const
    {
        if (!m_takes) return false;
        const auto& hdr = e.Cfg().hdr; const bool made = hdr.has_value();
        out.range = made ? pm::YuvColour::kLimited : 0; out.matrix = out.primaries = made ? pm::YuvColour::kBt2020 : 0; out.transfer = made ? kPq : 0;   // 0: the picture's own
        out.hdr_output = made || m_is.hdr; out.keep_dynamic_hdr = !made; out.replace_static_hdr = made;
        out.mastering_peak_nits = out.max_cll_nits = made ? hdr->curve.Peak() : 0; out.mastering_min_nits = made ? kBlack : 0; out.max_fall_nits = made ? hdr->curve.average : 0;
        return true;
    }
private:
    static constexpr int kRgb = 0; static constexpr float kBlack = 0.0001f;
    struct Film { pm::YuvColour codes; bool wide = false, hdr = false; bool operator==(const Film&) const = default; };
    static bool Named(int code) { return code != kUnnamed && code > 0; }
    void Is(const pm::YuvColour& codes, bool wide, bool hdr)
    {
        m_is = { { codes.matrix, codes.range == pm::YuvColour::kFull ? pm::YuvColour::kFull : pm::YuvColour::kLimited }, wide, hdr }; m_src.hdr = hdr;
        m_curve = m_by.Curve(m_src);
    }
    bool m_takes = false, m_came = false, m_had = false;
    HdrBy m_by; pm::Source m_src;
    Film m_is; std::optional<pm::hdr::SdrCurve> m_curve;
};

}  // namespace pme
