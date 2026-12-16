// Module "to_core": the one settings -> pushcore translation (logic/settings/to_core.h) that the MPC-HC filter, VapourSynth + mpv
// D3D11 and the VLC / Kodi bridge all call. Contract: for the same settings, choice and facts, every route gives the filter's bytes,
// except where its route data (kRoutes, generated from schema/settings.json) holds a word - and then only for a choice that uses that
// word, and only in that word's fields (copying them over gives the filter's bytes) - or runs no upscaler; ForRoute changes only the
// rows the route fixes, and fixes Off what a stage it lacks would do. One table, every pushcore route x fixture.
#include "logic_test.h"
#include "../../logic/auto/decide.h"
#include "../../routes/dshow/src/PushMpcNrWire.h"
#include "../../logic/settings/route_tells.h"
#include "../../logic/settings/to_core.h"
#include "../../logic/settings/core_intake.h"
#include "../../logic/settings/same_graph.h"
#include <cmath>
#include <cstring>

using namespace pm;

namespace {
struct Plan : PushCoreSettings { uint32_t plan = 0; };   // a plan-carrying type, as the filter's (part B's plan rides with it)
// a choice that uses one route word (0: none) on top of a plain FG choice; take: copy that word's fields from the filter's bytes
struct Fx { const char* name; void (*set)(Choice&); unsigned word; void (*take)(Plan& b, const Plan& a); };
const Fx kFx[] = {
    { "plain",          [](Choice&) {},                                                                   0, nullptr },
    { "dlssg lite",     [](Choice& c) { c.fgMethod = FgMethod::Dlssg; c.fgQuality = kDlssgLiteQ; },        0, nullptr },
    { "anime deband",   [](Choice& c) { c.deband = true; c.debandStrength = 3; },                          0, nullptr },
    { "anime, deband off", [](Choice& c) { c.deband = false; c.debandStrength = 3; },                      0, nullptr },
    { "grain Auto",     [](Choice& c) { c.grainRemoval = 2; },                                             0, nullptr },
    { "part B",         [](Choice& c) { c.built = 4; },                                                    settings::kHold_builtMult,
      [](Plan& b, const Plan& a) { b.multiplier = a.multiplier; b.plan = a.plan; b.fgBackend = a.fgBackend; } },
};
}  // namespace

LOGIC_MODULE(to_core)
{
    Display d; d.height = 2160;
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
                CHECK_EQ(std::memcmp(&a, &b, sizeof(a)) != 0, (k.holds & fx.word) != 0);
                if (fx.take) fx.take(b, a);
                CHECK(std::memcmp(&a, &b, sizeof(a)) == 0);   // field level: nothing but the word's fields differs
                CHECK_EQ(a.grainRemoval, c.grainRemoval);
                CHECK_EQ(b.fgLite, uint32_t(c.fgMethod == FgMethod::Dlssg));   // the performance mode Auto planned is the one that runs, in every player
                HeldFill(b, s, c, in.features, false);   // a caller that takes every picture at once: no pass that waits for the next one
                CHECK(b.grainRemoval == 0 && b.heldFrames == 0);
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
    for (int r = 0; r < kRouteCount; ++r) {
        const Route& k = kRoutes[r];
        if (!(k.stages & settings::kStage_core)) continue;
        const bool draws = r == kRoutePcMpv || r == kRoutePcVs;
        Settings s; Choice c; c.hdr = ForRoute(s, RouteId(r)).sdrToHdr != kOff; c.hdrItm = true; c.hdrBoost = HdrBoost::High; c.hdrLimit = true;
        CoreIn in; in.route = RouteId(r); in.display = &d; in.hdrOut = true; in.displayPeak = 1000; in.displayFull = 250;
        const Plan p = ToCore<Plan>(s, c, in);
        CHECK_MSG(((p.extMask & PUSHCORE_EXT_SDR_CURVE) != 0) == draws && p.videoHdr == 0, "%s: the core %s the curve", k.id, draws ? "does not draw" : "draws");
        CHECK(!draws || (p.sdrCurveWhite == 203.0f && std::fabs(p.sdrCurveGain - 3.926f) < 0.001f && p.sdrCurveGamma == 2.2f && p.sdrCurveAverage == 150.0f));
        CHECK(!draws || GraphPart(p).extMask == PUSHCORE_EXT_SDR_CURVE);   // on / off is another graph, its numbers are not
        s.displayPeak = 300; c.hdrLimit = false; const Plan user = ToCore<Plan>(s, c, in);
        CHECK(!draws || (user.sdrCurveWhite == 135.0f && user.sdrCurveAverage == 0.0f));   // the user's Display peak wins; no limiter
        in.features2 = PUSHCORE_FEATURE2_EABI; CHECK(!(ToCore<Plan>(s, c, in).extMask & PUSHCORE_EXT_SDR_CURVE)); in.features2 = ~0u;   // an older core
        in.srcHdr = true; CHECK(!(ToCore<Plan>(s, c, in).extMask & PUSHCORE_EXT_SDR_CURVE)); in.srcHdr = in.hdrOut = false; CHECK(!(ToCore<Plan>(s, c, in).extMask & PUSHCORE_EXT_SDR_CURVE));
    }
    // F30: a switch row's Auto is 2 (gated) only with its row's core gate (wire::kAutoGate); the SubtitleHoldAuto unlock Off takes it away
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
    // a core without the two gates: Auto is the preset's autoOn (neither row there: off), a pinned On still sends Subtitle Hold; HUD Lock goes to no core without it
    CoreIn bare = in; bare.features = ~uint32_t(PUSHCORE_FEATURE_SUBTITLE_HOLD_AUTO | PUSHCORE_FEATURE_HUD_LOCK); Settings both; both.subtitleHold = both.hudLock = 1;
    const Plan bareAuto = ToCore<Plan>(Settings{}, c, bare), bareOn = ToCore<Plan>(both, c, bare);
    CHECK(bareAuto.subtitleHold == 0 && bareOn.subtitleHold == 1);
    CHECK(bareAuto.hudLock == 0 && bareOn.hudLock == 0);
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
        { kRoutePcBridgeFg, "Sharper, SDR to HDR, Limit bright scenes" }, { kRoutePcBridgeSr, "SDR to HDR, Limit bright scenes" },
        { kRoutePcKodi, "SDR to HDR, Limit bright scenes" }, { kRouteNvl, "Neural Rendering, HdrToSdr, Limit bright scenes" } };
    for (const auto& row : rows) { const std::string t = RouteTells(s, row.r); CHECK_MSG(t == row.says, "%s: '%s', not '%s'", kRoutes[row.r].id, t.c_str(), row.says); }
    for (int r = 0; r < kRouteCount; ++r) CHECK_MSG(RouteTells(Settings{}, RouteId(r)).empty(), "%s: speaks of a setting nobody set", kRoutes[r].id);
    int lines = 0; std::string line; const auto log = [&](const std::string& l) { ++lines; line = l; };
    TellRoute(Settings{}, kRoutePcKodi, log); CHECK(lines == 0);
    TellRoute(s, kRoutePcKodi, log); CHECK(lines == 1 && line == "settings this player does not take (Kodi on Windows): SDR to HDR, Limit bright scenes");
}
