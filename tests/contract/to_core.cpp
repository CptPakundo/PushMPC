// Module "to_core": the one settings -> pushcore translation (logic/settings/to_core.h) that the MPC-HC filter, VapourSynth + mpv
// D3D11 and the VLC / Kodi bridge all call. Contract: for the same settings, choice and facts, every route gives the filter's bytes,
// except where its route data (kRoutes, generated from schema/settings.json) holds a word - and then only for a choice that uses that
// word, and only in that word's fields (copying them over gives the filter's bytes) - or runs no upscaler; ForRoute changes only the
// rows the route fixes, and fixes Off what a stage it lacks would do. One table, every pushcore route x fixture.
#include "logic_test.h"
#include "../../routes/dshow/src/PushMpcAuto.h"
#include "../../routes/dshow/src/PushMpcNrWire.h"
#include "../../logic/settings/to_core.h"
#include <cstring>

using namespace pm;

namespace {
struct Plan : PushCoreSettings { uint32_t plan = 0; };   // a plan-carrying type, as the filter's (part B's plan rides with it)
// a choice that uses one route word (0: none) on top of a plain FG choice; take: copy that word's fields from the filter's bytes
struct Fx { const char* name; void (*set)(Choice&); unsigned word; void (*take)(Plan& b, const Plan& a); };
const Fx kFx[] = {
    { "plain",          [](Choice&) {},                                                                   0, nullptr },
    { "dlssg lite",     [](Choice& c) { c.fgMethod = FgMethod::Dlssg; c.fgQuality = kDlssgLiteQ; },        settings::kHold_liteFg,
      [](Plan& b, const Plan& a) { b.fgLite = a.fgLite; } },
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
}
