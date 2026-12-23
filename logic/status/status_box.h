// The status text as a picture a player lays over its film: when it shows (StatusWhen) and what is painted of it (StatusPainter), in two
// parts that stand one under the other: the text, painted when a word changes, and the graphs with their units and figures, at most once a
// second. Pure: the times come in, nothing here waits, draws on a card or reads a setting. Who asks and on which thread: platform/os/status_box.h.
#pragma once
#include <array>
#include <memory>
#include "osd_paint.h"
#include "status_now.h"

namespace pm {

// declared, the user's card of 12-06 ("Dim to 40 %"): how long the box shows in Brief; after how long without news it rests in Always, and how strong
inline constexpr double kStatusBriefMs = 3000, kStatusRestMs = 10000;
inline constexpr float kStatusRest = 0.4f;
// How a route hands its pictures out: how long a picture of the graphs stands (painting them is the dear part, osd_paint.h), and whether the player may
// take its pictures ahead, several at once (OsdPaced)
struct StatusPace { double graphMs = 1000; bool ahead = true; };

// news: when the box last had something new to say (its first showing, a change). next = when this answer changes by itself, 0 = not
struct StatusWhen { bool show = false; float share = 1.0f; double next = 0; };
inline StatusWhen StatusWhenOf(const OsdLook& look, double news, double ms)
{
    if (!look.on) return {};
    if (look.always) return ms < news + kStatusRestMs ? StatusWhen{ true, 1.0f, news + kStatusRestMs } : StatusWhen{ true, kStatusRest, 0 };
    return ms < news + kStatusBriefMs ? StatusWhen{ true, 1.0f, news + kStatusBriefMs } : StatusWhen{};
}

// One part as painted. serial: never the same for two paintings in one process, so whoever has drawn a part knows it again, also after its
// own output was made anew. canvas: osd_paint.h's bytes (B G R A, colours multiplied by A), x, y its place in the output. under: for a route that lays it in
// the film's own light.
struct StatusPart { uint64_t serial = 0; OsdCanvas canvas; OsdUnder under; };
// What to lay over the film: the parts never overlap, lay each where it says. graphs: null without them
struct StatusPicture { std::shared_ptr<const StatusPart> text, graphs; };
struct StatusAsk { unsigned w = 0, h = 0; OsdInk ink = OsdInk::Srgb; bool operator==(const StatusAsk&) const = default; };

class StatusPainter {
public:
    explicit StatusPainter(const StatusPace& pace = {}) : m_pace(pace) {}
    // the same parts again while nothing in them changed. live: the pictures' times (100 ns), null = no graph. No lines: an empty picture
    const StatusPicture& Paint(const std::vector<std::vector<OsdSeg>>& segs, const OsdLook& look, const StatusAsk& ask, const OsdLetters& ls, const OsdGraphLive<>* live, int64_t now100ns, float share)
    {
        const float cellH = float(ls.cellH), scale = OsdScale(ask.h, cellH);
        const std::vector<std::wstring> lines = FitOsdLines(segs, [&](wchar_t c) { return double(ls.glyph[OsdGlyphIndex(c)][1] * scale); }, OsdMaxAdvance(ask.w, ask.h, cellH), kOsdLines);
        if (lines.empty()) { m_now = {}; m_text = {}; m_graphs = {}; return m_now; }
        const OsdStackSnap* snap = nullptr; const bool graph = look.stats && live;
        const OsdLayout lo = graph ? OsdStackedLayout(lines, ls.glyph, cellH, ask.w, ask.h, look.right, *live, now100ns, 1e7, &m_width, m_snap, snap, m_pace.graphMs, m_pace.ahead)
                                   : OsdLayoutFor(lines, ls.glyph, cellH, ask.w, ask.h, look.right);
        const int cut = snap ? int(lo.graph[1]) : INT_MAX;   // a whole pixel (osd_text.h gTop)
        const size_t words = size_t(lo.lines.back().first + lo.lines.back().second);
        OsdLayout part = lo; part.glyphs.resize(words); part.runs.clear();
        Part(m_text, m_now.text, part, {}, ls, ask, share, 0, cut);
        if (!snap) { m_now.graphs = {}; m_graphs = {}; return m_now; }
        part.lines = { { 0, 0 } }; part.glyphs.assign(lo.glyphs.begin() + ptrdiff_t(words), lo.glyphs.end()); part.runs = lo.runs;
        for (auto& r : part.runs) r.first -= int(words);
        Part(m_graphs, m_now.graphs, part, { snap->g1.geom, snap->g2.geom, snap->t3 }, ls, ask, share, cut, INT_MAX);
        return m_now;
    }

private:
    struct Keep { OsdPainter painter; float share = 0; };
    static void Part(Keep& k, std::shared_ptr<const StatusPart>& to, const OsdLayout& lo, const OsdGraphs& g, const OsdLetters& ls, const StatusAsk& ask, float share, int top, int bottom)
    {
        if (!k.painter.Paint(lo, g, ls, ask.ink, ask.w, ask.h, top, bottom) && k.share == share && to) return;
        static std::atomic<uint64_t> serial{ 0 };
        auto made = std::make_shared<StatusPart>(StatusPart{ ++serial, k.painter.canvas, OsdUnderOf(ask.ink, share) });
        if (share < 1.0f) OsdFade(made->canvas, share);
        k.share = share; to = std::move(made);
    }
    StatusPace m_pace; Keep m_text, m_graphs; StatusPicture m_now; OsdWidthLatch m_width; OsdStackSnap m_snap;
};

}  // namespace pm
