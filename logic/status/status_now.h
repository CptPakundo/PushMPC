// What the status text says at this moment, for every player: the facts a route gives (Facts), the last change of them (the one latch: the
// box's change row and the app's record both read it) and the box's lines made of both. Pure: no clock (ms of any steady clock come in), no
// system, no drawing. A route gives what it knows; a fact left at its "not known" leaves its words or its whole row out.
#pragma once
#include <optional>
#include "lack.h"
#include "osd_sources.h"

namespace pm { namespace live {

struct Counts { long long late = 0, made = 0, real = 0, skipped = 0; };   // pictures late, made ones and film ones dropped, film pictures skipped: a running count, the text takes it from the video's start
struct Facts {
    OsdState st;                        // what runs
    Gpu gpu;                            // names the methods (osd_text.h)
    unsigned w = 0, h = 0, outW = 0, outH = 0;
    double fps = 0, outFps = 0;         // the source's rate and the rate aimed for, never a measured one: it would differ at every look
    std::string engine;                 // the engine's name and count where no method of the status has it (an engine without pushcore)
    std::wstring off;                   // nothing runs: the reason
    bool settled = true;                // false = a graph that has shown no picture yet: shown as it was opened, never a change (it names its upscaler later)
    std::vector<Lack> lacks;            // for the app: what the user switched on and does not run here (live_show.h Lacks)
    // from here on for the box alone
    bool offByChoice = false;           // off because the user wants it so: no reason is shown
    bool passing = false;               // a quick graph on its way out: the box says what runs, but it is no change and no news for the app
    bool foreign = false;               // another program uses the card now (the reason of a step down)
    OsdVersions ver;                    // pushmpc empty = not read
    std::optional<double> measuredFps;  // pictures that came out, a second; shown while stepped down or after late ones
    std::optional<double> gpuMs;        // our work a source picture; 0 = not measured yet
    double planMs = 0; bool guess = false;   // what the plan counts for it until then; guess: with a first estimate in it
    std::optional<std::vector<OsdNowItem>> now;   // what Auto does at this moment, most important first; none of it = steady
    bool srcHdr = false;
    OsdFacts pic;                       // the Video and Picture rows' words; its sizes and rate are taken from above
    OsdSources outside;                 // the display, the decoder, the film's HDR facts
    std::optional<Counts> counts;
    std::optional<OsdStats> stats;      // Detailed + stats: the intervals, the queue, the renderer; its counts are taken from counts
};

inline constexpr double kChangeMs = 3000, kReasonMs = 15000, kVersionsMs = 5000;   // the change row; how long a reason waits for its change; the versions in Basic

class StatusNow {
public:
    void New() { *this = StatusNow(); }   // another video
    // true = the box has news (a change, or the graph after a quick one): Brief starts over. why: from the place that decided, None = it does not know
    bool Take(const Facts& f, OsdWhy why, const std::wstring& note, double ms)
    {
        if (!m_any) m_open = ms;
        m_f = f; m_any = true;
        if (f.counts) {
            if (!m_counted) m_base = *f.counts;
            m_counted = true;
            const Counts c = Since(); const double s = ms / 1000;
            m_late.Add(s, c.late); m_made.Add(s, c.made); m_real.Add(s, c.real);
        }
        if (why != OsdWhy::None) { m_why = why; m_note = note; m_whyMs = ms; }
        if (!f.off.empty()) { m_shown.reset(); m_passed.reset(); m_until = 0; Told(); return false; }
        if (f.passing) { if (!m_shown) m_passed = f.st; return false; }
        if (!f.settled) return false;
        bool news = false;
        if (!m_shown) {
            news = m_passed && Differ(*m_passed, f.st); Told();
        } else if (Differ(*m_shown, f.st)) {
            const OsdWhy w = Reason(f, ms);
            // a second step inside the window (the count first, the method a moment later): one line from the state before the first, its reason
            // kept unless this step names its own
            if (ms >= m_until) m_was = *m_shown;
            if (ms >= m_until || w != OsdWhy::None) { m_changeWhy = w; m_changeNote = m_note; }
            m_until = ms + kChangeMs; news = true; ++m_changes; Told();
        }
        m_shown = f.st; m_passed.reset();
        return news;
    }
    bool Any() const { return m_any; }
    const Facts& Now() const { return m_f; }
    unsigned Changes() const { return m_changes; }
    std::vector<OsdSeg> Change() const { return OsdChangeSegments(m_was, *m_shown, m_f.gpu, m_changeWhy, m_changeNote); }   // the last one; only after one

    // the box's rows, one per line; the width guard and the painting come after
    std::vector<std::vector<OsdSeg>> Lines(OsdDetail d, double ms) const
    {
        if (!m_any) return {};
        OsdLinesV2In in; const Counts c = Since();
        if (!m_f.ver.pushmpc.empty()) in.versions = OsdVersionsRow(m_f.ver);
        in.versionsInBasic = ms - m_open < kVersionsMs;
        if (m_shown && ms < m_until) in.change = OsdChangeRowSegments(m_was, *m_shown, m_f.gpu, m_changeWhy, m_changeNote);
        OsdHeadIn h; h.st = m_f.st; h.engine = stored::Wide(m_f.engine); h.off = !m_f.off.empty(); h.offEnabled = !m_f.offByChoice; h.offWhy = m_f.off;
        h.srcFps = m_f.fps; h.measuredFps = m_f.measuredFps.value_or(m_f.outFps);
        h.outFps = m_f.fps > 0 && m_f.st.fgLevel == 0 ? m_f.outFps : h.measuredFps;   // stepped down: the measured rate (the count stays the target)
        h.late10s = m_counted && OsdLate10s(m_late.Recent(c.late), m_made.Recent(c.made), m_real.Recent(c.real));
        in.head = OsdHeadlineSegments(h, m_f.gpu);
        if (!h.off && d != OsdDetail::Basic) {
            std::vector<std::wstring> phrases;
            if (m_f.now) in.autoNow = OsdAutoNowRow(phrases = OsdNowPhrases(*m_f.now));
            OsdFacts v = m_f.pic; v.srcW = m_f.w; v.srcH = m_f.h; v.srcFps = m_f.fps; v.outW = m_f.outW; v.outH = m_f.outH; v.hdrIn = m_f.srcHdr; v.sdrToHdr = m_f.st.hdr;
            in.video = OsdVideoRow(v, m_f.outside); in.hdr = OsdHdrRow(m_f.outside, v.hdrIn); in.display = OsdDisplayRow(m_f.outside);
            in.picture = OsdPictureRow(v.picture, phrases, OsdHdrText(v, m_f.outside));
            if (m_f.gpuMs) in.gpu = OsdGpuRow(*m_f.gpuMs, 1000.0 / std::max(1.0, m_f.fps), m_f.planMs, m_f.guess);
            if (m_counted && c.late + c.made + c.real > 0) in.drops = OsdDropsRow(c.late, c.made, c.real, c.skipped);   // an amber dot explained
            if (d == OsdDetail::Stats && m_f.stats) {
                OsdStats s = *m_f.stats;
                if (m_counted) { s.late = c.late; s.dropGen = c.made; s.dropReal = c.real; s.skippedIn = c.skipped; }
                in.stats = OsdStatsRows(s);
            }
        }
        return OsdLinesV2(d, in);
    }
    // when Lines says something else by itself (a row's time is over); 0 = not before the next Take
    double Next(double ms) const
    {
        double n = 0;
        for (const double t : { m_until, m_open + kVersionsMs }) if (m_any && t > ms && (n == 0 || t < n)) n = t;
        return n;
    }

private:
    bool Differ(const OsdState& a, const OsdState& b) const { return !OsdChangeSegments(a, b, m_f.gpu, OsdWhy::None).empty(); }
    Counts Since() const { const Counts c = m_f.counts.value_or(m_base); return { c.late - m_base.late, c.made - m_base.made, c.real - m_base.real, c.skipped - m_base.skipped }; }
    void Told() { m_why = OsdWhy::None; m_note.clear(); }
    // the given reason while it is fresh; else what the facts say by themselves
    OsdWhy Reason(const Facts& f, double ms)
    {
        if (m_why != OsdWhy::None && ms - m_whyMs < kReasonMs) return m_why;
        m_note.clear();
        const OsdState &a = *m_shown, &b = f.st;
        return a.battery != b.battery ? (b.battery ? OsdWhy::Battery : OsdWhy::Mains) : a.vrr != b.vrr ? OsdWhy::Vrr
             : a.fgLevel != b.fgLevel ? (b.fgLevel > a.fgLevel ? OverWhy(f.foreign) : OsdWhy::DeliveryOk) : OsdWhy::None;
    }
    Facts m_f; bool m_any = false; double m_open = 0;
    Counts m_base; bool m_counted = false; OsdRecent m_late, m_made, m_real;
    std::optional<OsdState> m_shown, m_passed; OsdState m_was; double m_until = 0; unsigned m_changes = 0;
    OsdWhy m_why = OsdWhy::None, m_changeWhy = OsdWhy::None; std::wstring m_note, m_changeNote; double m_whyMs = 0;
};

} }  // namespace pm::live
