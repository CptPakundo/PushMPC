// step_park: what outlives a graph change, on rows of the shared runner (step_seq.h): the parked idle graph and the cold groups after a reset.
#include "logic_test.h"
#include "step_seq.h"
#include "engine/include/pushmpc/cold_groups.h"
#include "logic/auto/step/admission.h"
#include <memory>
#include <string>

// park (pm::ParkedGraph, the filter's second retired slot, P291 / P293 / P302): graphs 1 to 3, releases counted, each op drained as the filter
// drains it. slot g= the retired slot now holds g; park [older] a swap starts (quiet mode keeps an older one); retire [quiet] its retire; take a
// quiet moment; unpark an abandoned swap; close the retired slot's graph is released. Fields: r1 r2 r3 (releases), slot (0 empty), has, older.
// cold (pushmpc::ColdGroups): start a reset pair; take [none] one group (none: a pair without generated frames) -> cold warm. Fields: cold warm
namespace {
SeqSubject ParkSubject()
{
    struct S { pm::ParkedGraph<int> p; int g[4] = { 0, 1, 2, 3 }, rel[4] = {}; int* slot = nullptr; };
    const auto s = std::make_shared<S>();
    SeqSubject r;
    r.name = [](const std::string&, double&) { return false; };
    r.ops["slot"] = [s](SeqArgs& a) { s->slot = &s->g[int(a.Num("g")) & 3]; return std::string(); };
    r.ops["park"] = [s](SeqArgs& a) { if (const int* g = s->p.Park(s->slot, a.Flag("older"))) ++s->rel[*g]; return std::string(); };
    r.ops["retire"] = [s](SeqArgs& a) { const bool quiet = a.Flag("quiet"); while (const int* g = s->p.TakeAtRetire(quiet)) ++s->rel[*g]; return std::string(); };
    r.ops["take"] = [s](SeqArgs&) { while (const int* g = s->p.Take()) ++s->rel[*g]; return std::string(); };
    r.ops["unpark"] = [s](SeqArgs&) { while (const int* g = s->p.Unpark(s->slot)) ++s->rel[*g]; return std::string(); };
    r.ops["close"] = [s](SeqArgs&) { if (s->slot) ++s->rel[*s->slot]; s->slot = nullptr; return std::string(); };
    r.fields = { { "r1", [s] { return double(s->rel[1]); } }, { "r2", [s] { return double(s->rel[2]); } }, { "r3", [s] { return double(s->rel[3]); } }, { "slot", [s] { return s->slot ? double(*s->slot) : 0.0; } },
                 { "has", [s] { return double(s->p.Has()); } }, { "older", [s] { return double(s->p.HasOlder()); } } };
    return r;
}
SeqSubject ColdSubject()
{
    struct S { pushmpc::ColdGroups c; int cold = 0, warm = 0; };
    const auto s = std::make_shared<S>();
    SeqSubject r;
    r.name = [](const std::string&, double&) { return false; };
    r.ops["start"] = [s](SeqArgs&) { s->c.Start(); return std::string(); };
    r.ops["take"] = [s](SeqArgs& a) { const bool group = !a.Flag("none"), cold = s->c.Take(group); s->cold += cold; s->warm += group && !cold; return std::string(cold ? "cold" : "warm"); };
    r.fields = { { "cold", [s] { return double(s->cold); } }, { "warm", [s] { return double(s->warm); } } };
    return r;
}
}  // namespace

LOGIC_MODULE(step_park)
{
    const std::string p1 = "slot g=1; park; want r1=0 slot=0 has=1; ", q2 = "slot g=1; park older; slot g=2; retire quiet; want r1=0 has=1 older=0; park older; want r1=0 r2=0 slot=0 older=1; ";
    std::string storm;
    for (int i = 0; i < 20; ++i) storm += std::string(i ? "; " : "") + "start; take none ?warm; take ?cold; take none ?warm; take ?cold; take n=9 ?warm";   // a 3x stream, 12 pairs between 20 seeks (the reset pair makes no group)
    const SeqRow rows[] = {
        { "park", "kept through the swap's start, released once after the retire; the old graph stays", p1 + "slot g=2; retire; take", "r1=1 r2=0 slot=2 has=0" },
        { "park", "a flush before the handover releases it once", p1 + "take; close; take; close; retire", "r1=1 r2=0 has=0" },
        { "park", "a stop after the handover releases both slots, each once", p1 + "slot g=2; take; close; take", "r1=1 r2=1 slot=0" },
        { "park", "an abandoned swap puts it back; the rebuild closes it once", p1 + "unpark; want r1=0 slot=1 has=0; unpark; close", "r1=1" },
        { "park", "an abandoned swap with the slot taken releases it", p1 + "slot g=3; unpark; want slot=3; close", "r1=1 r3=1 has=0" },
        { "park", "a second park hands the first back; nothing retired parks nothing", p1 + "slot g=3; park; want r1=1; park; take; take", "r1=1 r3=1" },
        { "park", "quiet mode: not at the swap's retire, once at the next quiet moment", p1 + "slot g=2; retire quiet; want r1=0 has=1; take; take", "r1=1 r2=0 has=0" },
        { "park", "quiet mode: the graph of the swap before goes at the next swap's retire, the newest at the quiet moment, each once", q2 + "slot g=3; retire quiet; want r1=1 r2=0 has=1 older=0; take; take", "r1=1 r2=1 r3=0 has=0" },
        { "park", "quiet mode: an abandoned swap puts the newest back and releases the older one once", q2 + "unpark", "r1=1 r2=0 slot=2 has=0" },
        { "cold", "seek storm: the first 2 groups after each of 20 seeks are cold, every other group counts", storm, "cold=40 warm=180" },
    };
    SeqRows(lt_counts_, "step park", { { "park", ParkSubject }, { "cold", ColdSubject } }, rows, __FILE__, __LINE__);
}
