// Module "to_core": the one settings -> pushcore translation (logic/settings/to_core.h) that the MPC-HC filter, VapourSynth + mpv
// D3D11 and the VLC / Kodi bridge all call. Contract: for the same settings, choice and facts, every route gives the filter's bytes,
// except where its route data (kRoutes, generated from schema/settings.json) holds a word - and then only for a choice that uses that
// word, and only in that word's fields (copying them over gives the filter's bytes) - or runs no upscaler; ForRoute changes only the
// rows the route fixes, and fixes Off what a stage it lacks would do. One table, every pushcore route x fixture.
#include "logic_test.h"
#include "gpu_cards.h"
#include "../../logic/auto/decide_text.h"
#include "../../logic/settings/core_fill.h"
#include "../../logic/settings/route_tells.h"
#include "../../logic/settings/to_core.h"
#include "../../logic/settings/core_intake.h"
#include "../../logic/settings/same_graph.h"
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace pm;

namespace {
struct Plan : PushCoreSettings { uint32_t plan = 0; };   // a plan-carrying type, as the filter's (part B's plan rides with it)
struct Fx { const char* name; void (*set)(Choice&); };   // what a choice says on top of a plain FG one
const Fx kFx[] = {
    { "plain",          [](Choice&) {} },
    { "dlssg lite",     [](Choice& c) { c.fgMethod = FgMethod::Dlssg; c.fgQuality = kDlssgLiteQ; } },
    { "anime deband",   [](Choice& c) { c.deband = true; c.debandStrength = 3; } },
    { "anime, deband off", [](Choice& c) { c.deband = false; c.debandStrength = 3; } },
    { "grain Auto",     [](Choice& c) { c.grainRemoval = 2; } },
    { "part B",         [](Choice& c) { c.built = 4; } },
};
}  // namespace

LOGIC_MODULE(to_core)
{
    Display d; d.height = 2160; const Gpu g = test::Family(kRtx50, L"NVIDIA GeForce RTX 5090");
    for (int r = 0; r < kRouteCount; ++r) {
        const Route& k = kRoutes[r];
        if (!(k.stages & settings::kStage_core)) continue;   // another engine: its own reader
        const bool sr = k.stages & settings::kStage_sr;
        for (int hdr = 0; hdr < 2; ++hdr)   // SDR / HDR source and output
            for (const Fx& fx : kFx) {
                Settings s; Choice c; c.multiplier = 2; c.fgMethod = FgMethod::Vfg; c.sr = sr; c.srLevel = 2; fx.set(c);
                CoreIn in; in.srcHdr = in.hdrOut = hdr != 0; in.visW = 1920; in.visH = 1080; in.display = &d;
                const Plan a = ToCore<Plan>(s, c, in);
                in.route = RouteId(r);
                Plan b = ToCore<Plan>(s, c, in);
                CHECK(std::memcmp(&a, &b, sizeof(a)) == 0);   // every pushcore route asks for the same as the filter's
                CHECK_EQ(a.grainRemoval, c.grainRemoval);
                CHECK_EQ(b.fgLite, uint32_t(c.fgMethod == FgMethod::Dlssg));   // the performance mode Auto planned is the one that runs, in every player
                for (const int waits : { kLateHeld, kLateGrain, 0 }) {   // what a caller cannot wait for does not run, and what runs is what it is told to wait for
                    HeldFill(b, s, c, waits); CHECK(b.grainRemoval == (waits ? c.grainRemoval : 0) && (waits == kLateHeld || !b.heldFrames) && LateBy(b) <= waits && (LateBy(b) > 0) == (b.heldFrames || b.grainRemoval)); }
                c.sr = true; c.artifactReduction = true;   // no upscaler: none of its fields; a caller's target wins over Auto's 4K
                s.target = UpscaleTarget::P1440; b = ToCore<Plan>(s, c, in);
                CHECK_EQ(b.sr, uint32_t(sr));
                CHECK_EQ(b.srTarget, uint32_t(k.callerTarget ? PUSHCORE_SR_TARGET_1440P : PUSHCORE_SR_TARGET_4K));
            }
        // ForRoute: from a settings struct with every row off its words, exactly the rows the route fixes change
        Settings p; settings::Poison(p);
        const Settings f = ForRoute(p, RouteId(r));
        CHECK_EQ(settings::Diffs(p, f), k.forces);
        CHECK_EQ(int(f.hdrToSdr), int(r == kRouteDshow ? p.hdrToSdr : r == kRoutePcVs || r == kRoutePcMpv ? HdrToSdr::PushMpc : HdrToSdr::Player));   // who tone-maps, the exact word
        CHECK(sr || f.sharper == kOff);
        CHECK((k.stages & settings::kStage_nr) || f.cleanUp == kOff);
        CHECK((k.stages & settings::kStage_hdr) || f.sdrToHdr == kOff);
    }
    // SDR to HDR with PushMPC's curve, one row per pushcore route: the core draws it (the numbers travel), except where the route draws its own
    // output conversion ("present": the DirectShow filter); a route that fixes SDR to HDR Off never picks it. HDR sources and SDR screens: nothing
    for (int n = 0; n < 2 * kRouteCount; ++n) {   // each route with a player that says nothing, then one that shows HDR10
        const int r = n % kRouteCount; const unsigned answers = n < kRouteCount ? 0u : settings::kAnswer_hdr10;
        const Route& k = kRoutes[r];
        if (!(k.stages & settings::kStage_core)) continue;
        const bool draws = r == kRoutePcMpv || r == kRoutePcVs || r == kRoutePcBridgeSr || (r == kRoutePcKodi && answers);   // the last: for an HDR output of the core, which VLC never asks for (its own output draws, pm_pc_hdr)
        Settings s; Choice c; c.hdr = ForRoute(s, RouteId(r), answers).sdrToHdr != kOff; c.hdrItm = true; c.hdrBoost = HdrBoost::High; c.hdrLimit = true;
        CoreIn in; in.route = RouteId(r); in.display = &d; in.hdrOut = true; in.displayPeak = 1000; in.displayFull = 250;
        const Plan p = ToCore<Plan>(s, c, in);
        CHECK_MSG(((p.extMask & PUSHCORE_EXT_SDR_CURVE) != 0) == draws && p.videoHdr == 0, "%s: the core %s the curve", k.id, draws ? "does not draw" : "draws");
        CHECK(!draws || (p.sdrCurveWhite == 203.0f && std::fabs(p.sdrCurveGain - 3.926f) < 0.001f && p.sdrCurveGamma == 2.2f && p.sdrCurveAverage == 150.0f));
        CHECK(!draws || GraphPart(p).extMask == PUSHCORE_EXT_SDR_CURVE);   // on / off is another graph, its numbers are not
        s.displayPeak = 300; c.hdrLimit = false; const Plan user = ToCore<Plan>(s, c, in);
        CHECK(!draws || (user.sdrCurveWhite == 135.0f && user.sdrCurveAverage == 0.0f));   // the user's Display peak wins; no limiter
        in.srcHdr = true; CHECK(!(ToCore<Plan>(s, c, in).extMask & PUSHCORE_EXT_SDR_CURVE)); in.srcHdr = in.hdrOut = false; CHECK(!(ToCore<Plan>(s, c, in).extMask & PUSHCORE_EXT_SDR_CURVE));
    }
    // an engine of a host's own that has the curve alone (CurveFor): the same rule and numbers. bits: the film's bits per pixel (< 0: not known); screen: HDR 1 / 0, -1 nobody can tell
    const struct { const char* id; int own, screen; bool hdrFilm, ten; double bits; HdrBoost boost; bool limit; float peak, gain, average; bool grain = false; } curves[] = {   // peak 0: it is not shown in HDR
        { "Auto on an HDR screen", kAuto, 1, false, false, -1, HdrBoost::Auto, true, 649.6f, 2.2f, 150 }, { "... a clean film", kAuto, 1, false, false, 1, HdrBoost::Auto, true, 1000, 3.926f, 150 }, { "... of 10 bit", kAuto, 1, false, true, -1, HdrBoost::Auto, true, 1000, 3.926f, 150 },
        { "Auto, no HDR", kAuto, 0, false, false, -1, HdrBoost::Auto, true }, { "Auto, not known", kAuto, -1, false, false, -1, HdrBoost::Auto, true }, { "Off", kOff, 1, false, false, -1, HdrBoost::Auto, true }, { "an HDR film", 1, 1, true, true, -1, HdrBoost::Auto, true },
        { "On, not known", 1, -1, false, false, -1, HdrBoost::Low, true, 406, 1, 150 }, { "On, no HDR", 1, 0, false, false, -1, HdrBoost::Low, true }, { "no limit", 1, 1, false, false, -1, HdrBoost::Low, false, 406, 1, 0 },
        { "Auto, a large fast film, grain removal by hand", kAuto, 1, false, false, -1, HdrBoost::Auto, true, 649.6f, 2.2f, 150, true } };   // whether there is time for both the engine's own plan says
    for (const auto& r : curves) {
        Settings own; own.sdrToHdr = r.own; own.hdrBoost = r.boost; own.hdrLimit = r.limit; Source film; film.hdr = r.hdrFilm; film.tenBit = r.ten; film.bppEq = r.bits; if (r.grain) { own.grainRemoval = 1; film.w = 3840; film.h = 2160; film.fps = 240; } Display on; on.hdr = r.screen > 0; on.hdrRead = r.screen >= 0;
        const auto k = CurveFor(own, film, on, 1000, 250); const bool same = k && r.peak > 0 && std::fabs(k->Peak() - r.peak) < 0.5f && std::fabs(k->gain - r.gain) < 0.001f && k->average == r.average;
        CHECK_MSG(k ? same : r.peak == 0, "%s: up to %.1f cd/m2, gain %.3f, average %.0f", r.id, k ? k->Peak() : 0.0, k ? k->gain : 0.0, k ? k->average : 0.0); }
    // F30: a switch row's Auto is 2 (gated) with its row's core gate (wire::kAutoGate); the SubtitleHoldAuto unlock Off takes it away
    Settings s; Choice c; c.multiplier = 2; c.fgMethod = FgMethod::Vfg; CoreIn in; in.display = &d;
    const Plan off = ToCore<Plan>(s, c, in); in.subtitleAutoUnlock = true; const Plan on = ToCore<Plan>(s, c, in);
    CHECK(off.subtitleHold == 0 && on.subtitleHold == 2 && off.hudLock == 2);
    // NrFillCore (ToCore's NR step): Custom (not an Auto preset, with or without the core's dials) and NR off keep today's fields: no bit,
    // NrLook's tone / structure, nothing else (an Auto preset's dials: contract core_wire (13))
    struct { bool nr, nrAuto, dials; } const kNrKeep[] = { { true, false, true }, { false, true, true }, { true, false, false } };
    for (const auto& k : kNrKeep) {
        PushCoreSettings p{}; p.structSize = sizeof p; p.nr = k.nr; p.nrTone = 0.4f; p.nrStructure = 0.5f;
        NrFillCore(p, k.nrAuto, NrPresetDials(NrPreset::Maximum), k.dials);
        CHECK(p.extMask == 0 && p.nrTone == 0.4f && p.nrStructure == 0.5f && p.nrIntensity == 0.0f && p.nrSize == 0);
    }
    s.subtitleHold = kOff; s.hudLock = 1; const Plan pinned = ToCore<Plan>(s, c, in);   // a pinned Off and On win over the gate
    CHECK(pinned.subtitleHold == 0 && pinned.hudLock == 1);
    // f05: the user preset's share of a source frame is what the core's own stages read, on every pushcore route. The shipped presets' share
    // is the core's default and is not sent (their bytes as before); a change of it alone, from one user share to another too, is seen by the hosts, on the same graph
    const policy::Set shipped = policy::Build({}); policy::Policy low = policy::Find(shipped, "visuals")->order.policy;
    low.id = "low"; low.name = "Low share"; low.readOnly = false; low.menuOrder.reset(); low.numbers = { { "share", 0.3 } };
    policy::Policy mid = low; mid.id = "mid"; mid.name = "Half"; mid.numbers = { { "share", 0.5 } };
    policy::Install(policy::Build({ { "low", policy::format(low) }, { "mid", policy::format(mid) } }));
    const auto sent = [&](const char* preset, int r) { Settings x; x.preset = preset; CoreIn at; at.display = &d; at.route = RouteId(r); return ToCore<Plan>(x, c, at); };
    const auto read = [](const PushCoreSettings& p) { PushCoreSettings x{}; return pushmpc::eabi::Intake(&p, x) ? pushmpc::eabi::BudgetShare(x) : 0.0; };
    for (int r = 0; r < kRouteCount; ++r) if (kRoutes[r].stages & settings::kStage_core) {
        const Plan a = sent("visuals", r), b = sent("low", r), m = sent("mid", r);
        CHECK_EQ(read(b), 0.3);
        CHECK(!SameGraph(a, b) && !SameGraph(b, m) && SameGraph(GraphPart(a), GraphPart(b)) && SameGraph(GraphPart(b), GraphPart(m)));
    }
    // what a preset and the user pick for the core's parts, through the one plan, on every pushcore route: a pick row's Auto is the first of the preset's order (the shipped
    // one's is the core's own: no bit), the user's own word wins, another pick is another graph; a colour row is sent beside its siblings' 100 %, on the same graph, and 100 % is no setting
    const auto order = [&](const char* id, const char* type, const char* first) { policy::Policy p = low; p.id = p.name = id; p.numbers.clear(); p.orders = { { type, {}, "", { { first, {}, {} } } } }; return policy::File{ id, policy::format(p) }; };
    const policy::Set& picks = policy::Install(policy::Build({ order("fast", "motion.source", "push.motion-fastest"), order("veyra", "subtitle.hold", "veyra.subtitlehold") }));
    for (const policy::Entry& e : picks.entries) CHECK_MSG(e.err.empty(), "%s: %s", e.id.c_str(), e.err.c_str());
    const auto plan = [&](int r, const char* preset, auto set) { Settings x; x.preset = preset; set(x); Source src; src.w = 1920; src.h = 1080; src.fps = 24; CoreIn at; at.display = &d; at.route = RouteId(r); at.visW = 1920; at.visH = 1080;
        Choice y = Decide(x, src, d, Costs{}, g); y.multiplier = 2; y.fgMethod = FgMethod::Fsr; return ToCore<Plan>(x, y, at); };
    const auto slot = [](const Plan& p, pushmpc::eabi::Impl i) { return p.extMask & PUSHCORE_EXT_IMPL_PICK ? (p.implPick >> pushmpc::eabi::kImplSlots[size_t(i)].shift) & 15u : 0u; };
    for (int r = 0; r < kRouteCount; ++r) if (kRoutes[r].stages & settings::kStage_core) {
        using pushmpc::eabi::Impl; const auto none = [](Settings&) {};
        const Plan a = plan(r, "visuals", none), b = plan(r, "fast", none), v = plan(r, "veyra", none), user = plan(r, "fast", [](Settings& x) { x.implMotion = 3; });
        CHECK_MSG(!(a.extMask & (PUSHCORE_EXT_IMPL_PICK | PUSHCORE_EXT_COLOR_GRADE)) && a.implPick == 0 && a.colorGrade == 0, "%s: the shipped preset sends a pick", kRoutes[r].id);
        CHECK_MSG(slot(b, Impl::Motion) == 2 && slot(v, Impl::Subtitle) == 2 && slot(user, Impl::Motion) == 3, "%s: the preset's pick does not reach the core: motion %u, subtitles %u, the user's %u", kRoutes[r].id, slot(b, Impl::Motion), slot(v, Impl::Subtitle), slot(user, Impl::Motion));
        CHECK(!SameGraph(GraphPart(a), GraphPart(b)) && !SameGraph(GraphPart(b), GraphPart(user)));
        const Plan c50 = plan(r, "visuals", [](Settings& x) { x.colorContrast = 50; }), c100 = plan(r, "visuals", [](Settings& x) { x.colorContrast = 100; });
        CHECK_MSG(c50.colorGrade == 0x64643264u && SameGraph(GraphPart(a), GraphPart(c50)) && !LiveSame(a, c50) && c100.colorGrade == PUSHCORE_COLOR_UNCHANGED, "%s: colour word %08x", kRoutes[r].id, c50.colorGrade);
    }
    // the optional picture settings, on every pushcore route: Off sends nothing (the struct as before the fields, its new tail zero); two steps and supersampling are a graph
    // of their own with srTarget still the output; areas only with frame generation: on is another graph, another box is the same one
    for (int r = 0; r < kRouteCount; ++r) if (kRoutes[r].stages & settings::kStage_core) {
        const auto send = [&](auto set, int mult = 2) { Settings x; set(x); x = ForRoute(x, RouteId(r)); Choice y = c; wire::Resolve(x, y.wire.v); y.multiplier = mult; y.sr = true; CoreIn at; at.display = &d; at.route = RouteId(r); return ToCore<Plan>(x, y, at); };
        constexpr uint32_t kBoth = PUSHCORE_EXT_SR_EXTRA | PUSHCORE_EXT_AREAS;
        const Plan a = send([](Settings&) {}), two = send([](Settings& x) { x.twoSteps = 1; }), both = send([](Settings& x) { x.twoSteps = x.supersampling = 1; });
        const uint8_t none[sizeof a.srExtra + sizeof a.areas] = {};
        CHECK_MSG(!(a.extMask & kBoth) && std::memcmp(&a.srExtra, none, sizeof none) == 0, "PO-A off: %s sends something", kRoutes[r].id);
        const bool can = (kRoutes[r].stages & settings::kStage_sr) && r != kRoutePcBridgeSr && r != kRoutePcBridgeFg;   // VLC's output takes one size, enlarged in one step. Written out: the route's data is what is tested
        const auto runs = [](const Plan& p) { const auto e = pushmpc::eabi::Resolve(p, pushmpc::eabi::MayOf(p), true, true); return int(e.twoSteps) + 2 * int(e.above); };   // a host sends every pin, the core drops what its run does not use
        CHECK_MSG(runs(a) == 0 && runs(two) == (can ? 1 : 0) && runs(both) == (can ? 3 : 0) && SameGraph(a, two) == !can && two.srTarget == a.srTarget, "PO-A two steps: %s runs %d, %d", kRoutes[r].id, runs(two), runs(both));
        const Plan corner = send([](Settings& x) { x.areas = areas::TopRight; }), mine = send([](Settings& x) { x.areas = areas::Mine; x.areaList = "10,20.5,30,40;TopRight"; }), bad = send([](Settings& x) { x.areas = areas::Mine; x.areaList = "10,20"; }), empty = send([](Settings& x) { x.areas = areas::Mine; });
        const uint16_t box[4] = { 100, 205, 400, 605 };
        CHECK_MSG(corner.extMask & mine.extMask & PUSHCORE_EXT_AREAS && std::memcmp(mine.areas, box, sizeof box) == 0 && std::memcmp(mine.areas[1], corner.areas[0], sizeof box) == 0, "PO-A areas sent: %s", kRoutes[r].id);
        // a list that cannot be read: the bit without a box, which the core names once; an empty one is nothing
        CHECK_MSG((bad.extMask & PUSHCORE_EXT_AREAS) && std::memcmp(&bad.srExtra, none, sizeof none) == 0 && !(empty.extMask & PUSHCORE_EXT_AREAS), "PO-C areas refused: %s", kRoutes[r].id);
        CHECK_MSG(!SameGraph(GraphPart(a), GraphPart(corner)) && SameGraph(GraphPart(corner), GraphPart(mine)) && !LiveSame(corner, mine) && !HoldsOnlyRebuild(a, corner), "PO-A areas graph: %s", kRoutes[r].id);
        CHECK_MSG(!(send([](Settings& x) { x.areas = areas::TopRight; }, 1).extMask & PUSHCORE_EXT_AREAS), "PO-A areas sent: %s without added frames", kRoutes[r].id);
        // grain put back: Off by default; only with grain removal, and live
        const auto back = [&](int removal, bool on) { return send([&](Settings& x) { x.grainRemoval = removal; x.grainRestore = on; }); }; const Plan grain = back(1, true);
        CHECK_MSG(!((a.extMask | back(1, false).extMask | back(0, true).extMask) & PUSHCORE_EXT_GRAIN_BACK) && (!grain.grainRemoval || grain.extMask & PUSHCORE_EXT_GRAIN_BACK) && SameGraph(GraphPart(grain), GraphPart(back(1, false))), "grain back: %s", kRoutes[r].id);
        // Colour vision assist: Off (whatever its strength) sends nothing; on, its word, live, on the same graph; only where the core is who draws it, written out here: not where the filter's own drawing
        // or VLC's output does, nor into a video that is made with the plug-in alone
        const auto eyes = [&](int kind, int percent, unsigned answers = 0) { Settings x; x.colourVision = kind; x.colourVisionStrength = percent; x = ForRoute(x, RouteId(r), answers); Choice y = c; wire::Resolve(x, y.wire.v); y.multiplier = 2; CoreIn at; at.display = &d; at.route = RouteId(r); return ToCore<Plan>(x, y, at); };
        const Plan off = eyes(0, 50), weak = eyes(2, 100), less = eyes(2, 50); const bool draws = r == kRoutePcMpv || r == kRoutePcKodi;
        CHECK_MSG(!(off.extMask & PUSHCORE_EXT_COLOUR_VISION) && off.colourVision == 0, "Colour vision assist off: %s sends something", kRoutes[r].id);
        CHECK_MSG(weak.colourVision == (draws ? 2u | 100u << 8 : 0u) && less.colourVision == (draws ? 2u | 50u << 8 : 0u) && !!(weak.extMask & PUSHCORE_EXT_COLOUR_VISION) == draws && SameGraph(GraphPart(off), GraphPart(weak)) && LiveSame(off, weak) == !draws && LiveSame(weak, less) == !draws, "Colour vision assist: %s sends %x", kRoutes[r].id, weak.colourVision);
        if (r == kRoutePcVs) CHECK(eyes(2, 100, settings::kAnswer_plays).colourVision == (2u | 100u << 8));
    }
    int other = 0; for (const auto& f : policy::builtin::kFiles) if (std::string(f.id) != "types") { const Plan a = sent(f.id, kRouteDshow); other += (a.extMask & PUSHCORE_EXT_BUDGET_SHARE) || read(a) != policy::NumberOf(f.id, policy::Num::Share); }
    CHECK_EQ(other, 0);
    policy::Install(policy::Build({}));
}

// the log line of an open: what the user set and the route does not honour (typed per route: a route that learns a setting changes its row here)
LOGIC_MODULE(route_tells)
{
    Settings s; s.sharper = 4; s.cleanUp = kNrAuto; s.sdrToHdr = 1; s.hdrToSdr = HdrToSdr::Player; s.hdrLimit = false;
    const struct { RouteId r; const char* says; } rows[] = {
        { kRouteDshow, "" }, { kRoutePcMpv, "HdrToSdr" }, { kRoutePcVs, "HdrToSdr" },
        { kRoutePcBridgeFg, "Upscaling (a VLC filter keeps the video's size, PushMPC's video output for VLC enlarges it), SDR to HDR (PushMPC's video output for VLC does it, VLC undoes a change of colours made in a filter), Limit bright scenes" },
        { kRoutePcBridgeSr, "" },
        { kRoutePcKodi, "SDR to HDR (Kodi 21 shows every picture of an add-on as ordinary video)" }, { kRouteNvl, "Neural Rendering, HdrToSdr, Limit bright scenes" },
        { kRouteMpvNvl, "Neural Rendering, HdrToSdr, Limit bright scenes" }, { kRouteMpvVulkan, "Upscaling, Neural Rendering, HdrToSdr" }, { kRouteKodiPortable, "Upscaling, Neural Rendering, HdrToSdr" },
        { kRouteMpvApple, "Upscaling, Neural Rendering, SDR to HDR (mpv on a Mac does not say whether the screen shows HDR), HdrToSdr, Limit bright scenes" }, { kRouteKodiNvl, "Neural Rendering, HdrToSdr, Limit bright scenes" },
        { kRouteVlcPortable, "Upscaling (a VLC filter keeps the video's size, PushMPC's video output for VLC enlarges it), Neural Rendering, SDR to HDR (VLC undoes a change of colours made in a filter; on a Mac PushMPC's video output for VLC does it), HdrToSdr, Limit bright scenes" },
        { kRouteVlcGl, "Upscaling, Neural Rendering, HdrToSdr" } };
    for (const auto& row : rows) { const std::string t = RouteTells(s, row.r); CHECK_MSG(t == row.says, "%s: '%s', not '%s'", kRoutes[row.r].id, t.c_str(), row.says); }
    for (int r = 0; r < kRouteCount; ++r) if (std::string(kRoutes[r].engine) == "portable" && std::none_of(std::begin(rows), std::end(rows), [&](const auto& row) { return row.r == r; }))   // the others of our own engines: one text
        CHECK_MSG(RouteTells(s, RouteId(r)) == "Upscaling, Neural Rendering, SDR to HDR, HdrToSdr, Limit bright scenes", "%s: '%s'", kRoutes[r].id, RouteTells(s, RouteId(r)).c_str());
    // ... Off is taken where a level is not
    Settings off; off.sharper = kOff; for (const RouteId r : { kRouteVsPortable, kRouteMpvVulkan, kRouteCapture, kRouteKodiPortable, kRouteVlcGl }) CHECK_MSG(RouteTells(off, r).empty() && ForRoute(off, r).sharper == kOff, "%s: '%s'", kRoutes[r].id, RouteTells(off, r).c_str());
    // film grain: every engine beside the core takes it out and puts it back, so nothing of it is told of as not taken; an output (vlc_gl) shows what they made
    Settings g; g.grainRemoval = 1; g.grainStrength = 1; g.grainRestore = true;
    for (int r = 0; r < kRouteCount; ++r) if (r != kRouteVlcGl) { const Settings got = ForRoute(g, RouteId(r)); CHECK_MSG(got.grainRemoval == 1 && got.grainStrength == 1 && got.grainRestore && RouteTells(g, RouteId(r)).empty(), "%s: '%s'", kRoutes[r].id, RouteTells(g, RouteId(r)).c_str()); }
    Settings k; k.smoother = 4; CHECK(RouteTells(k, kRouteMpvApple) == "Frame generation" && RouteTells(k, kRouteMpvCpu).empty());   // a row the route takes from its option alone: the stored one is named
    for (int r = 0; r < kRouteCount; ++r) CHECK_MSG(RouteTells(Settings{}, RouteId(r)).empty(), "%s: speaks of a setting nobody set", kRoutes[r].id);
    // Colour vision assist beside a core that is too old for it: named with the reason where the core would draw it; a player that draws it itself needs none of the core
    Settings eyes; eyes.colourVision = 2; for (int r = 0; r < kRouteCount; ++r) if (kRoutes[r].stages & settings::kStage_vision) {
        const bool own = r == kRouteDshow || r == kRoutePcBridgeFg || r == kRoutePcBridgeSr; const unsigned plays = settings::kAnswer_plays;   // written out: the route's data is what is tested
        const std::string now = RouteTells(eyes, RouteId(r), plays), old = RouteTells(eyes, RouteId(r), plays, PUSHCORE_RECOLOURS - 1);
        CHECK_MSG(now.empty() && (own ? old.empty() : old.find("older than this player's part") != old.npos) && RouteTells(Settings{}, RouteId(r), plays, PUSHCORE_RECOLOURS - 1).empty() && !!(StagesWith(RouteId(r), PUSHCORE_RECOLOURS - 1) & settings::kStage_vision) == own && StagesWith(RouteId(r), PUSHCORE_RECOLOURS) == kRoutes[r].stages, "%s: '%s', beside an old core '%s'", kRoutes[r].id, now.c_str(), old.c_str()); }
    // ... and a player that draws it over the pictures of any engine asks none for it: no engine is named for not taking it, nor opened again for it. Another player's engine is still asked
    { Settings all = eyes; all.colourVisionStrength = 50; all.sharper = 3; const Settings capture = EnginePart(all, kRouteCapture), mpv = EnginePart(all, kRouteMpvVulkan);
      CHECK(!RouteTells(all, kRouteNvl).empty() && RouteTells(capture, kRouteNvl).empty() && capture.colourVision == 0 && capture.colourVisionStrength == Settings{}.colourVisionStrength && capture.sharper == 3 && mpv == EnginePart(all) && mpv.colourVision == 2 && mpv.colourVisionStrength == 50); }
    int lines = 0; std::string line; const auto log = [&](const std::string& l) { ++lines; line = l; };
    TellRoute(Settings{}, kRoutePcKodi, log); CHECK(lines == 0);
    TellRoute(s, kRoutePcKodi, log); CHECK(lines == 1 && line == "settings this player does not take (Kodi on Windows): SDR to HDR (Kodi 21 shows every picture of an add-on as ordinary video)");
    CHECK(RouteTells(s, kRoutePcKodi, settings::kAnswer_hdr10).empty());   // a Kodi that shows HDR10 honours all of them
    CHECK(RouteTells(s, kRoutePcBridgeFg, settings::kAnswer_enlarged).find("Upscaling") == std::string::npos && ForRoute(s, kRoutePcBridgeFg, settings::kAnswer_enlarged).sharper == s.sharper && ForRoute(s, kRoutePcBridgeFg).sharper == kOff);   // VLC's filter in front of an output that draws enlarged pictures
}
