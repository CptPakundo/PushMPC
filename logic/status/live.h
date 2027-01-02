// What plays, for the companion app (design v4 A5): one record per playing video, written by the player's route and read by the app. Pure:
// where a record is kept and when it dies is platform/os/live_table.h. The words are the on-screen status's own (osd_text.h), composed
// here once for every route, whatever the user shows on the screen; the last change stays until the next one.
//   Teller     a route says what it knows as often as it likes (Say); a record is handed on only when its text differs. What changed and why
//              comes from the one latch (status_now.h), which the picture's box reads too
//   Text, Read a record as one line of JSON. It ends with a sum over its text: one read while it was written over is none
#pragma once
#include <functional>
#include <optional>
#include "../../base/clock.h"
#include "../../base/fnv.h"
#include "../../base/utf8.h"
#include "../json.h"
#include "../settings/core_wire.h"   // kNoStep
#include "status_now.h"

namespace pm { namespace live {

struct Record {
    std::string player;                 // the player's program (players.json proc)
    std::vector<std::string> runs;      // the headline's parts; empty = off says why
    std::string off, video, change, why;
    int64_t changed = 0;                // the last change, seconds since 1970
    std::vector<Lack> lacks;            // what the user switched on and does not run (lack.h). A record without one is written as it was before there were any, and an app from then reads the others past them
    bool operator==(const Record&) const = default;
};

// nothing runs any more, since a call of the engine's has not come back (base/bounded_calls.h)
inline constexpr const wchar_t* kLeft = L"PushMPC's engine does not answer: the film goes on without it";
// ... and where nothing runs because the engine a film was meant for was not opened (lack.h EngineAway), that is the reason
inline void WithoutEngine(Facts& f)
{
    if (f.off.empty() && f.engine.empty() && OsdRunSegments(f.st, {}, f.gpu, {}).empty()) for (const Lack& l : f.lacks) if (l == EngineAway()) { f.off = kLeft; return; }
}

// the steps that the settings of a graph switch on and the method that runs does not have, nor the version of it that they pick by hand
inline std::vector<Lack> StepLacks(const OsdState& run, const PushCoreSettings& set)
{
    std::vector<Lack> l;
    const auto picked = [&](int row) { const wire::Target& t = wire::kRows[row].targets[0]; return int(wire::Raw(set, t) >> t.shift); };
    if (run.fg) for (const wire::NoStep& n : wire::kNoStep) {
        const wire::Row& row = wire::kRows[n.row];
        if (n.method == int(run.fgMethod) && picked(n.row) && !(n.unlessRow >= 0 && picked(n.unlessRow) == n.unless)) l.push_back({ wire::Name(row), "method" });
    }
    return l;
}
// the facts of a host that runs a pushcore graph itself: what the graph reports, the settings it was given, its count of pictures per source picture
inline Facts CoreFacts(const PushCoreStats& run, const PushCoreOutputInfo& out, const PushCoreSettings& set, uint32_t mult, unsigned w, unsigned h, double fps, bool srcHdr, const Gpu& g)
{
    Facts f; f.gpu = g; f.w = w; f.h = h; f.outW = out.width; f.outH = out.height; f.fps = fps; f.outFps = fps * (std::max)(1u, mult);
    PushCoreSettings s = set; s.multiplier = mult;
    f.st = OsdCoreState(run.fgBackend, run.srMethod, run.animeSrModel == ~0u ? -1 : int(run.animeSrModel), s);
    f.st.hdr = OsdSdrToHdrOn(srcHdr, out.hdrOutput != 0, true); f.settled = run.outputs > 0; f.lacks = StepLacks(f.st, s);
    // the core was asked for Colour vision assist and its pictures leave without: it is too old for it, or its pass could not be made
    if ((s.extMask & PUSHCORE_EXT_COLOUR_VISION) && !out.recoloured) f.lacks.push_back({ settings::kTable[settings::kRow_colourVision].key, g.stages & settings::kStage_vision ? "failed" : "oldCore" });
    return f;
}
// the facts of an engine without pushcore (mpv's names of them, pmeng.h "engine"), which runs one way for the whole video; "": none, the film as it is, and so no rate that anybody aims for
inline Facts EngineFacts(const std::string& id, unsigned w, unsigned h, unsigned outW, unsigned outH, double fps, int mult)
{
    static constexpr const char* kNames[][2] = { { "portable-cpu", "CPU engine" }, { "portable-vulkan", "GPU engine (Vulkan)" }, { "apple", "Apple VideoToolbox" },
        { "ml", "machine-learning frame generation" }, { "nvidia", "NVIDIA Video Effects" }, { "grain", "film grain removal" } };
    Facts f; f.w = w; f.h = h; f.outW = outW; f.outH = outH; f.fps = fps; f.outFps = id.empty() && mult <= 1 ? 0 : fps * (std::max)(1, mult); f.engine = id;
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
inline std::string Lacks(const std::vector<Lack>& all)   // as JSON, for the record and for the app's page
{
    std::string o;
    for (const Lack& l : all) o += (o.empty() ? "{\"row\":\"" : ",{\"row\":\"") + JsonEscape(l.row) + "\",\"why\":\"" + JsonEscape(l.why) + Printed("\",\"takes\":%.1f,\"left\":%.1f}", l.takes, l.left);
    return "[" + o + "]";
}
inline std::string Text(const Record& r)
{
    const auto q = [](const std::string& s) { return "\"" + JsonEscape(s) + "\""; };
    std::string runs;
    for (const auto& x : r.runs) runs += (runs.empty() ? "" : ",") + q(x);
    const std::string t = "{\"player\":" + q(r.player) + ",\"runs\":[" + runs + "],\"off\":" + q(r.off) + ",\"video\":" + q(r.video)
        + ",\"change\":" + q(r.change) + ",\"why\":" + q(r.why) + ",\"changed\":" + std::to_string(r.changed) + (r.lacks.empty() ? "" : ",\"lacks\":" + Lacks(r.lacks));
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
    if (const JValue* const l = v.get("lacks"); l && l->type == JValue::Array) for (const JValue& x : l->a) if (x.type == JValue::Object) { const auto n = [&](const char* k) { const JValue* const a = x.get(k); return a ? a->n : 0.0; }; r.lacks.push_back({ x.str("row"), x.str("why"), n("takes"), n("left") }); }
    return r;
}

class Teller {
public:
    using Put = std::function<void(const std::string&)>;
    // now: the record's time, seconds since 1970; ms: any steady clock
    Teller(std::string player, Put put, int64_t (*now)(), double (*ms)() = MonoMs) : m_put(std::move(put)), m_now(now), m_ms(ms) { m_said.player = std::move(player); }
    void New() { m_status.New(); m_said.change.clear(); m_said.why.clear(); m_said.changed = 0; }   // another video: no change yet
    void Again() { m_again = true; }   // what was written is gone: the next Say is handed on whatever it says
    // why: from the place that decided; None where it does not know. true = the box has news (status_now.h Take)
    bool Say(const Facts& f, OsdWhy why = OsdWhy::None, const std::wstring& note = {})
    {
        const unsigned changes = m_status.Changes(); const bool news = m_status.Take(f, why, note, m_ms());
        if (f.passing) return news;
        Record r = m_said;
        r.runs.clear(); r.off = Plain(f.off); r.video = Video(f); r.lacks = f.lacks;
        if (f.off.empty()) for (const OsdSeg& s : OsdRunSegments(f.st, f.outFps > 0 ? OsdRateText(f.fps, f.outFps) : std::wstring(), f.gpu, stored::Wide(f.engine))) r.runs.push_back(Plain(OsdSegText(s, false)));
        if (f.off.empty() && OsdFilmOn(f.outside)) r.runs.push_back(Plain(OsdFilmText(f.outside)));
        if (m_status.Changes() != changes) {
            r.change.clear(); r.why.clear(); r.changed = m_now();
            for (const OsdSeg& s : m_status.Change()) s.keep ? void(r.why = Plain(s.name.substr(s.name.find(L' ') + 1))) : void(r.change += (r.change.empty() ? "" : ", ") + Plain(OsdSegText(s, false)));
        }
        if (!m_again && r == m_said) return news;
        m_said = std::move(r); m_again = false;
        ++m_n;
        m_put(Text(m_said));
        return news;
    }
    const StatusNow& Status() const { return m_status; }
    uint64_t Written() const { return m_n; }

private:
    Put m_put; int64_t (*m_now)(); double (*m_ms)();
    StatusNow m_status; Record m_said; uint64_t m_n = 0; bool m_again = true;
};

} }  // namespace pm::live
