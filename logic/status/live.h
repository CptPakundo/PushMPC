// What plays, for the companion app (design v4 A5): one record per playing video, written by the player's route and read by the app. Pure:
// where a record is kept and when it dies is platform/os/live_table.h. The words are the on-screen status's own (osd_text.h), composed
// here once for every route, whatever the user shows on the screen; the last change stays until the next one.
//   Teller     a route says what it knows as often as it likes (Say); a record is handed on only when its text differs
//   Text, Read a record as one line of JSON. It ends with a sum over its text: one read while it was written over is none
#pragma once
#include <functional>
#include <optional>
#include "../../base/utf8.h"
#include "../hdr/side_trace.h"   // Fnv1a32
#include "../json.h"
#include "osd_text.h"

namespace pm { namespace live {

struct Facts {
    OsdState st;                        // what runs
    Gpu gpu;                            // names the methods (osd_text.h)
    unsigned w = 0, h = 0, outW = 0, outH = 0;
    double fps = 0, outFps = 0;         // the source's rate and the rate aimed for, never a measured one: it would differ at every look
    std::string engine;                 // the engine's name and count where no method of the status has it (an engine without pushcore)
    std::wstring off;                   // nothing runs: the reason
    bool settled = true;                // false = a graph that has shown no picture yet: shown as it was opened, never a change (it names its upscaler later)
};
struct Record {
    std::string player;                 // the player's program (players.json proc)
    std::vector<std::string> runs;      // the headline's parts; empty = off says why
    std::string off, video, change, why;
    int64_t changed = 0;                // the last change, seconds since 1970
    bool operator==(const Record&) const = default;
};

// the facts of a host that runs a pushcore graph itself: what the graph reports, the settings it was given, its count of pictures per source picture
inline Facts CoreFacts(const PushCoreStats& run, const PushCoreOutputInfo& out, const PushCoreSettings& set, uint32_t mult, unsigned w, unsigned h, double fps, bool srcHdr, const Gpu& g)
{
    Facts f; f.gpu = g; f.w = w; f.h = h; f.outW = out.width; f.outH = out.height; f.fps = fps; f.outFps = fps * (std::max)(1u, mult);
    PushCoreSettings s = set; s.multiplier = mult;
    f.st = OsdCoreState(run.fgBackend, run.srMethod, run.animeSrModel == ~0u ? -1 : int(run.animeSrModel), s);
    f.st.hdr = OsdSdrToHdrOn(srcHdr, out.hdrOutput != 0, true); f.settled = run.outputs > 0;
    return f;
}
// the facts of an engine without pushcore (mpv's names of them, pmeng.h "engine"), which runs one way for the whole video
inline Facts EngineFacts(const std::string& id, unsigned w, unsigned h, unsigned outW, unsigned outH, double fps, int mult)
{
    static constexpr const char* kNames[][2] = { { "portable-cpu", "CPU engine" }, { "portable-vulkan", "GPU engine (Vulkan)" }, { "apple", "Apple VideoToolbox" },
        { "ml", "machine-learning frame generation" }, { "nvidia", "NVIDIA Video Effects" } };
    Facts f; f.w = w; f.h = h; f.outW = outW; f.outH = outH; f.fps = fps; f.outFps = fps * (std::max)(1, mult); f.engine = id;
    for (const auto& n : kNames) if (id == n[0]) f.engine = n[1];
    if (mult > 1) f.engine = std::to_string(mult) + "x " + f.engine;
    return f;
}

inline std::string Plain(const std::wstring& t)   // the box's marks are for the box
{
    std::wstring o;
    for (const wchar_t c : OsdStripMarks(t)) if (c != kOsdDot) o += c;
    const size_t a = o.find_first_not_of(L' ');
    return a == o.npos ? std::string() : stored::Bytes(std::wstring_view(o).substr(a, o.find_last_not_of(L' ') - a + 1));
}
inline std::string Video(const Facts& f)
{
    if (!f.w || !f.h) return {};
    char b[96]; int n = std::snprintf(b, sizeof(b), "%ux%u", f.w, f.h);
    if (f.outW && f.outH && (f.outW != f.w || f.outH != f.h)) std::snprintf(b + n, sizeof(b) - n, " → %ux%u", f.outW, f.outH);
    return b;
}

inline constexpr char kSum[] = ",\"sum\":";
inline std::string Sum(const std::string& t) { return std::to_string(Fnv1a32(t.data(), t.size())) + "}"; }
inline std::string Text(const Record& r)
{
    const auto q = [](const std::string& s) { return "\"" + JsonEscape(s) + "\""; };
    std::string runs;
    for (const auto& x : r.runs) runs += (runs.empty() ? "" : ",") + q(x);
    const std::string t = "{\"player\":" + q(r.player) + ",\"runs\":[" + runs + "],\"off\":" + q(r.off) + ",\"video\":" + q(r.video)
        + ",\"change\":" + q(r.change) + ",\"why\":" + q(r.why) + ",\"changed\":" + std::to_string(r.changed);
    return t + kSum + Sum(t);
}
inline std::optional<Record> Read(const std::string& text)
{
    JValue v; std::string err;
    const size_t end = text.rfind(kSum);
    if (end == text.npos || text.compare(end + sizeof(kSum) - 1, text.find_last_not_of(' ') + 2 - end - sizeof(kSum), Sum(text.substr(0, end))) != 0) return {};
    if (!JsonParse(text, v, err) || v.type != JValue::Object) return {};
    const JValue *runs = v.get("runs"), *changed = v.get("changed");
    if (!runs || runs->type != JValue::Array) return {};
    Record r{ v.str("player"), {}, v.str("off"), v.str("video"), v.str("change"), v.str("why"), changed ? int64_t(changed->n) : 0 };
    for (const JValue& x : runs->a) r.runs.push_back(x.s);
    return r;
}

class Teller {
public:
    using Put = std::function<void(const std::string&)>;
    Teller(std::string player, Put put, int64_t (*now)()) : m_put(std::move(put)), m_now(now) { m_said.player = std::move(player); }
    void New() { m_shown.reset(); m_said.change.clear(); m_said.why.clear(); m_said.changed = 0; }   // another video: no change yet
    void Again() { m_again = true; }   // what was written is gone: the next Say is handed on whatever it says
    // why: from the place that decided; None where it does not know: the change then stands without a reason
    void Say(const Facts& f, OsdWhy why = OsdWhy::None, const std::wstring& note = {})
    {
        Record r = m_said;
        r.runs.clear(); r.off = Plain(f.off); r.video = Video(f);
        if (f.off.empty()) {
            if (!f.engine.empty()) r.runs.push_back(f.engine);
            for (const OsdSeg& s : OsdRunSegments(f.st, f.outFps > 0 ? OsdRateText(f.fps, f.outFps) : std::wstring(), f.gpu)) r.runs.push_back(Plain(OsdSegText(s, false)));
        }
        if (why != OsdWhy::None) { m_why = why; m_note = note; }
        if (m_shown && f.off.empty() && f.settled)
            if (const auto c = OsdChangeSegments(*m_shown, f.st, f.gpu, m_why, m_note); !c.empty()) {
                r.change.clear(); r.why.clear();
                for (const OsdSeg& s : c) s.keep ? void(r.why = Plain(s.name.substr(s.name.find(L' ') + 1))) : void(r.change += (r.change.empty() ? "" : ", ") + Plain(OsdSegText(s, false)));
                r.changed = m_now();
            }
        if (f.settled) { m_why = OsdWhy::None; m_note.clear(); m_shown.reset(); if (f.off.empty()) m_shown = f.st; }
        if (!m_again && r == m_said) return;
        m_said = std::move(r); m_again = false;
        ++m_n;
        m_put(Text(m_said));
    }
    uint64_t Written() const { return m_n; }

private:
    Put m_put; int64_t (*m_now)();
    Record m_said; std::optional<OsdState> m_shown; OsdWhy m_why = OsdWhy::None; std::wstring m_note; uint64_t m_n = 0; bool m_again = true;
};

} }  // namespace pm::live
